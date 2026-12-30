#include "engine/PollEngine.h"

#include "io/WinSerialTransport.h"
#include "protocol/ModbusRtu.h"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>

#include <QDateTime>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace {

inline qint64 nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline double nsToMs(qint64 ns)
{
    return double(ns) / 1000000.0;
}

// 混合等待：距截止 > 2 ms 时粗睡（留 1 ms 余量），末段 ≤ 2 ms 自旋
void waitUntil(qint64 deadlineNs, const std::atomic<bool>& stopFlag)
{
    for (;;) {
        if (stopFlag.load(std::memory_order_relaxed))
            return;
        const qint64 remain = deadlineNs - nowNs();
        if (remain <= 0)
            return;
        if (remain > 2000000) {
            std::this_thread::sleep_for(std::chrono::nanoseconds(remain - 1000000));
        } else {
            while (nowNs() < deadlineNs && !stopFlag.load(std::memory_order_relaxed))
                YieldProcessor();
            return;
        }
    }
}

} // namespace

PollEngine::PollEngine(QObject* parent)
    : QThread(parent)
{
}

PollEngine::~PollEngine()
{
    requestStop();
    if (QThread::isRunning()) {
        QThread::wait();
    }
    if (m_transport)
        m_transport->close();
}

void PollEngine::setTransport(std::unique_ptr<SerialTransport> transport)
{
    if (QThread::isRunning())
        return;
    m_transport = std::move(transport);
}

void PollEngine::setRecordCapacity(int capacity)
{
    m_recordCapacity = std::max(1, capacity);
}

void PollEngine::start(const PollConfig& cfg)
{
    if (QThread::isRunning())
        return;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_config = cfg;
        m_stats.reset();
        m_records.clear();
        m_framesTotal = 0;
        m_runStartWallMs = 0;
        m_runStartNs = 0;
        m_runEndNs = 0;
        m_firstT0Ns = 0;
    }
    m_stop.store(false);
    m_running.store(false);
    QThread::start();
}

void PollEngine::requestStop()
{
    m_stop.store(true);
}

bool PollEngine::isRunning() const
{
    return m_running.load();
}

void PollEngine::clearStats()
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_stats.reset();
    m_records.clear();
    m_framesTotal = 0;
    m_firstT0Ns = 0;
}

void PollEngine::appendRecord(const FrameRecord& rec, int targetPeriodMs)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_records.push_back(rec);
    while (int(m_records.size()) > m_recordCapacity)
        m_records.pop_front();
    if (m_framesTotal == 0)
        m_firstT0Ns = rec.t0Ns;
    m_stats.addFrame(rec);
    if (rec.kind == FrameKind::Regular)
        m_stats.addCadence(rec.frameIntervalMs, rec.e2eMs, targetPeriodMs);
    ++m_framesTotal;
}

Snapshot PollEngine::snapshot() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    Snapshot s = m_stats.snapshot();
    s.running = m_running.load();
    s.frames = m_framesTotal;
    s.recordCount = quint64(m_records.size());
    s.recordCapacity = quint64(m_recordCapacity);
    s.runStartWallMs = m_runStartWallMs;
    s.firstT0Ns = m_firstT0Ns;
    const qint64 endNs = (m_runEndNs != 0) ? m_runEndNs : nowNs();
    s.runElapsedMs = (m_runStartNs > 0) ? nsToMs(std::max<qint64>(0, endNs - m_runStartNs)) : 0.0;
    s.config = m_config;
    return s;
}

QVector<FrameRecord> PollEngine::takeRecords() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    QVector<FrameRecord> out;
    out.reserve(static_cast<int>(m_records.size()));
    for (const FrameRecord& r : m_records)
        out.push_back(r);
    return out;
}

void PollEngine::run()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    timeBeginPeriod(1);

    m_running.store(true);

    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_runStartWallMs = QDateTime::currentMSecsSinceEpoch();
        m_runStartNs = nowNs();
        m_runEndNs = 0;
    }

    auto finish = [this](bool portError, const QString& err) {
        if (m_transport)
            m_transport->close();
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            m_runEndNs = nowNs();
        }
        m_running.store(false);
        timeEndPeriod(1);
        emit stopped(portError, err);
    };

    if (!m_transport)
        m_transport = std::make_unique<WinSerialTransport>();
    SerialTransport* tr = m_transport.get();

    const PollConfig cfg = m_config;

    int enabledSegs[kMaxSegments];
    int nEnabled = 0;
    for (int i = 0; i < kMaxSegments; ++i) {
        if (cfg.seg[i].enabled)
            enabledSegs[nEnabled++] = i;
    }
    if (nEnabled == 0) {
        finish(true, QStringLiteral("未启用任何采集段"));
        return;
    }

    QString openErr;
    if (!tr->open(cfg.serial, &openErr)) {
        finish(true, openErr);
        return;
    }
    tr->purge();
    emit started();

    const qint64 periodNs = qint64(cfg.targetPeriodMs) * 1000000LL;
    const qint64 timeoutNs = qint64(cfg.timeoutMs) * 1000000LL;
    const qint64 t35Ns = qint64(std::llround(t35MsForBaud(cfg.serial.baudRate) * 1000000.0));

    // 启动前预检插入规则：禁用、帧号非法、报文校验不通过的规则跳过（界面会提前拦截非法配置）
    struct ActiveInsert {
        int ruleIndex = 0;
        quint64 triggerFrame = 0;
        QByteArray request;
        ModbusRequestInfo info;
    };
    QVector<ActiveInsert> activeInserts;
    for (int i = 0; i < kMaxInsertRules; ++i) {
        const InsertRule& rule = cfg.insert[i];
        if (!rule.enabled || rule.triggerFrame < 1 || rule.request.isEmpty())
            continue;
        const ModbusRequestInfo info = analyzeModbusRequest(rule.request);
        if (!info.valid)
            continue;
        ActiveInsert a;
        a.ruleIndex = i;
        a.triggerFrame = rule.triggerFrame;
        a.request = rule.request;
        a.info = info;
        activeInserts.append(a);
    }
    bool insertTriggered[kMaxInsertRules] = {};

    quint64 seq = 0;
    quint64 roundNo = 1;
    int nextSegPos = 0;          // 在 enabledSegs 中的游标，循环推进（段1→段2→段1…）
    quint64 regularCount = 0;    // 已完成的常规帧数（全局跨段计数，从 1）
    qint64 lastRegularT0 = 0;
    bool havePrevRegular = false;
    bool insertSincePrevRegular = false; // 上一常规帧后插入过数据包 → 下一常规帧间隔不计入节拍统计
    qint64 nextFrameStart = nowNs(); // 单帧节拍：相邻两帧 t0 目标间隔 = targetPeriodMs
    bool prevFrameFailed = false;
    bool ioError = false;
    QString ioErrMsg;

    // 执行一次完整的「发送请求 → 等响应 → 校验 → 记录时标」事务（常规帧与插入帧共用）
    auto executeFrame = [&](const QByteArray& request, const ModbusRequestInfo& info,
                            FrameRecord& rec, bool storeRaw) {
        rec.wallMsAtT0 = QDateTime::currentMSecsSinceEpoch();
        const qint64 t0 = nowNs();
        rec.t0Ns = t0;

        QString werr;
        const bool wok = tr->writeAll(request, std::max(1, cfg.timeoutMs), &werr);
        rec.t1Ns = nowNs();
        rec.sendMs = nsToMs(rec.t1Ns - t0);

        FrameResult result = FrameResult::FrameError;
        quint8 excCode = 0;
        QVector<quint16> regs;
        QByteArray respBuf;
        qint64 t2 = -1;
        qint64 t3 = 0;

        if (!wok) {
            t3 = nowNs();
            result = FrameResult::FrameError;
            ioError = true;
            ioErrMsg = werr;
        } else {
            const qint64 deadline = rec.t1Ns + timeoutNs;
            bool readErr = false;
            bool timedOut = false;
            for (;;) {
                QByteArray chunk;
                const int r = tr->waitAndRead(chunk, deadline);
                if (r < 0) {
                    readErr = true;
                    break;
                }
                if (r == 0) {
                    timedOut = true;
                    break;
                }
                if (t2 < 0)
                    t2 = nowNs();
                respBuf += chunk;
                const int need = expectedResponseLengthFor(respBuf, info);
                if (respBuf.size() >= need)
                    break;
            }

            if (readErr) {
                t3 = nowNs();
                result = FrameResult::FrameError;
                ioError = true;
                ioErrMsg = QStringLiteral("串口读取失败");
            } else if (timedOut) {
                t3 = deadline;
                result = FrameResult::Timeout;
            } else {
                t3 = nowNs();
                result = parseResponseForRequest(respBuf, request, info, &regs, &excCode);
            }

            if (result == FrameResult::Timeout || result == FrameResult::CrcError ||
                result == FrameResult::FrameError) {
                tr->purge();
            }
        }

        rec.t2Ns = t2;
        rec.t3Ns = t3;
        rec.result = result;
        rec.exceptionCode = (result == FrameResult::ExceptionCode) ? excCode : 0;
        if (result == FrameResult::Ok)
            rec.regs = regs;
        rec.slaveDelayMs = (t2 >= 0) ? nsToMs(t2 - rec.t1Ns) : -1.0;
        rec.responseMs = nsToMs(t3 - rec.t1Ns);
        rec.e2eMs = nsToMs(t3 - t0);
        rec.suspicious = (result == FrameResult::Ok) && prevFrameFailed;
        prevFrameFailed = (result != FrameResult::Ok);
        rec.seq = ++seq;
        if (storeRaw) {
            rec.requestRaw = request;
            rec.responseRaw = respBuf;
        }
    };

    while (!m_stop.load(std::memory_order_relaxed) && !ioError) {
        waitUntil(nextFrameStart, m_stop);
        if (m_stop.load(std::memory_order_relaxed) || ioError)
            break;

        {
            const SegmentConfig& sc = cfg.seg[enabledSegs[nextSegPos]];
            const quint64 triggerRound = roundNo;
            FrameRecord rec;
            rec.kind = FrameKind::Regular;
            rec.segIndex = quint8(enabledSegs[nextSegPos]);
            rec.slaveAddr = sc.slaveAddr;
            rec.startReg = sc.startReg;
            rec.regCount = sc.regCount;
            rec.round = triggerRound;

            const QByteArray req = buildReadHolding(sc.slaveAddr, sc.startReg, sc.regCount);
            ModbusRequestInfo info;
            info.valid = true;
            info.slaveAddr = sc.slaveAddr;
            info.function = 0x03;
            info.address = sc.startReg;
            info.quantity = sc.regCount;
            info.expectedNormalLength = 5 + 2 * int(sc.regCount);

            executeFrame(req, info, rec, false);

            const qint64 regT0 = rec.t0Ns;
            const qint64 regT3 = rec.t3Ns;
            rec.frameIntervalMs = (havePrevRegular && !insertSincePrevRegular)
                                      ? nsToMs(regT0 - lastRegularT0)
                                      : -1.0;
            lastRegularT0 = regT0;
            havePrevRegular = true;
            insertSincePrevRegular = false;
            ++regularCount;

            appendRecord(rec, cfg.targetPeriodMs);

            // 单帧间隔语义：下一帧起始 = max(本帧 t0 + 目标周期, 本帧 t3 + T3.5)
            nextFrameStart = std::max(regT0 + periodNs, regT3 + t35Ns);
            nextSegPos = (nextSegPos + 1) % nEnabled;
            if (nextSegPos == 0)
                ++roundNo;

            // 第 N 个常规帧完成且满足 T3.5 后，按规则顺序插入同帧号的报文（每条规则每次运行只触发一次）
            for (const ActiveInsert& ins : activeInserts) {
                if (insertTriggered[ins.ruleIndex] || ins.triggerFrame != regularCount)
                    continue;
                if (m_stop.load(std::memory_order_relaxed) || ioError)
                    break;
                waitUntil(nextFrameStart, m_stop);
                if (m_stop.load(std::memory_order_relaxed) || ioError)
                    break;

                insertTriggered[ins.ruleIndex] = true;
                FrameRecord irec;
                irec.kind = FrameKind::Insert;
                irec.insertIndex = quint8(ins.ruleIndex);
                irec.triggerFrame = regularCount;
                irec.round = triggerRound;
                irec.slaveAddr = ins.info.slaveAddr;
                irec.startReg = ins.info.address;
                irec.regCount = ins.info.quantity;
                irec.frameIntervalMs = -1.0;

                executeFrame(ins.request, ins.info, irec, true);
                appendRecord(irec, cfg.targetPeriodMs);

                // 插入帧同样占一个单帧节拍槽；后续常规帧间隔不计入统计以避免扰动
                nextFrameStart = std::max(irec.t0Ns + periodNs, irec.t3Ns + t35Ns);
                insertSincePrevRegular = true;
                if (ioError)
                    break;
            }
        }
    }

    if (ioError) {
        emit runError(ioErrMsg);
        finish(true, ioErrMsg);
    } else {
        finish(false, QString());
    }
}
