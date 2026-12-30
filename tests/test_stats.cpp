#include "FakeTransport.h"
#include "engine/PollEngine.h"
#include "engine/StatsAccumulator.h"
#include "export/CsvExporter.h"

#include <QDateTime>
#include <QFile>
#include <QStringList>
#include <QCoreApplication>
#include <QDir>
#include <QtTest>

#include <cmath>
#include <memory>

namespace {

// 临时目录：直接用 QDir::mkpath 创建（继承默认 ACL），避免 QTemporaryDir 在本机沙箱下 ACL 过严导致子进程无法写入
struct ScratchDir {
    QString path;
    ScratchDir()
    {
        static int counter = 0;
        const QString name = QStringLiteral("mfp_stats_%1_%2")
                                 .arg(QCoreApplication::applicationPid()).arg(++counter);
        path = QDir::tempPath() + QLatin1Char('/') + name;
        QDir().mkpath(path);
        if (!QDir(path).exists()) {
            // 受限环境（沙箱）下临时目录不可写时，退回当前目录（ctest 的构建目录）
            path = QDir::currentPath() + QLatin1Char('/') + name;
            QDir().mkpath(path);
        }
    }
    ~ScratchDir() { QDir(path).removeRecursively(); }
    QString filePath(const QString& name) const { return path + QLatin1Char('/') + name; }
};

FrameRecord makeFrame(quint8 seg, quint64 seq, quint64 round, quint8 slave, quint16 startReg, quint16 regCount,
                      FrameResult result)
{
    FrameRecord r;
    r.seq = seq;
    r.round = round;
    r.segIndex = seg;
    r.slaveAddr = slave;
    r.startReg = startReg;
    r.regCount = regCount;
    r.t0Ns = 1000000000LL;
    r.t1Ns = r.t0Ns + 100000;
    r.t2Ns = r.t1Ns + 2000000;
    r.t3Ns = r.t1Ns + 2100000;
    r.wallMsAtT0 = 1790000000000LL;
    r.frameIntervalMs = -1.0;
    r.sendMs = 0.1;
    r.slaveDelayMs = 2.0;
    r.responseMs = 2.1;
    r.e2eMs = 2.2;
    r.result = result;
    return r;
}

} // namespace

class TestStats : public QObject {
    Q_OBJECT
private slots:
    void histogramEmptyAndBasic();
    void histogramPercentileBuckets();
    void histogramOverflow();
    void accumulatorCountsAndStats();
    void accumulatorRoundOverrunTolerance();
    void accumulatorInsertSeparate();
    void ringBufferCoverage();
    void csvExportDetailAndSummary();
    void csvInsertRowAndSummary();
    void csvExportErrorPaths();
};

void TestStats::histogramEmptyAndBasic()
{
    MetricHistogram h;
    QCOMPARE(h.count(), quint64(0));
    MetricStat st = h.toStat();
    QCOMPARE(st.n, quint64(0));
    QCOMPARE(st.min, 0.0);
    QCOMPARE(st.avg, 0.0);
    QCOMPARE(st.max, 0.0);
    QCOMPARE(st.p95, 0.0);
    QCOMPARE(st.p99, 0.0);
    QCOMPARE(h.percentile(0.95), 0.0);

    h.add(1.0);
    QCOMPARE(h.count(), quint64(1));
    QCOMPARE(h.minMs(), 1.0);
    QCOMPARE(h.maxMs(), 1.0);
    QCOMPARE(h.avgMs(), 1.0);
    const double singleP95 = h.percentile(0.95);
    QVERIFY(singleP95 >= 1.0 - 1e-9 && singleP95 <= 1.1 + 1e-9);
    QCOMPARE(h.toStat().p95, singleP95);

    h.reset();
    QCOMPARE(h.count(), quint64(0));
    QCOMPARE(h.minMs(), 0.0);
    QCOMPARE(h.percentile(0.95), 0.0);

    // min/avg/max 精确
    h.add(1.0);
    h.add(2.0);
    h.add(4.0);
    QCOMPARE(h.count(), quint64(3));
    QCOMPARE(h.minMs(), 1.0);
    QCOMPARE(h.maxMs(), 4.0);
    QVERIFY(std::fabs(h.avgMs() - 7.0 / 3.0) < 1e-12);

    // 全同值
    MetricHistogram same;
    for (int i = 0; i < 10; ++i)
        same.add(3.0);
    QCOMPARE(same.count(), quint64(10));
    QCOMPARE(same.minMs(), 3.0);
    QCOMPARE(same.maxMs(), 3.0);
    QCOMPARE(same.avgMs(), 3.0);
    const double sameP95 = same.percentile(0.95);
    const double sameP99 = same.percentile(0.99);
    QVERIFY(sameP95 >= 3.0 - 1e-9 && sameP95 <= 3.1 + 1e-9);
    QVERIFY(sameP99 >= 3.0 - 1e-9 && sameP99 <= 3.1 + 1e-9);
}

void TestStats::histogramPercentileBuckets()
{
    MetricHistogram h;
    for (int i = 0; i < 98; ++i)
        h.add(1.0);
    h.add(5.0);
    h.add(5.0);
    QCOMPARE(h.count(), quint64(100));

    const double p50 = h.percentile(0.50);
    const double p95 = h.percentile(0.95);
    const double p99 = h.percentile(0.99);
    // 98% 样本在 1.0 附近 → P50/P95 落在 1.0 桶；P99 必须落到 5.0 桶
    QVERIFY(p50 >= 1.0 - 1e-9 && p50 <= 1.1 + 1e-9);
    QVERIFY(p95 >= 1.0 - 1e-9 && p95 <= 1.1 + 1e-9);
    QVERIFY(p99 >= 5.0 - 1e-9 && p99 <= 5.1 + 1e-9);

    MetricStat st = h.toStat();
    QCOMPARE(st.n, quint64(100));
    QCOMPARE(st.min, 1.0);
    QCOMPARE(st.max, 5.0);
    QVERIFY(std::fabs(st.avg - (98 * 1.0 + 2 * 5.0) / 100.0) < 1e-9);
    QVERIFY(st.p95 >= 1.0 - 1e-9 && st.p95 <= 1.1 + 1e-9);
    QVERIFY(st.p99 >= 5.0 - 1e-9 && st.p99 <= 5.1 + 1e-9);

    // 跨桶边界：99% 在 1.0、1% 在 5.0 → P95/P99 都在 1.0 桶（第 99 个样本）
    MetricHistogram edge;
    for (int i = 0; i < 99; ++i)
        edge.add(1.0);
    edge.add(5.0);
    const double e95 = edge.percentile(0.95);
    const double e99 = edge.percentile(0.99);
    QVERIFY(e95 >= 1.0 - 1e-9 && e95 <= 1.1 + 1e-9);
    QVERIFY(e99 >= 1.0 - 1e-9 && e99 <= 1.1 + 1e-9);
}

void TestStats::histogramOverflow()
{
    MetricHistogram h;
    h.add(2500.0);
    QCOMPARE(h.count(), quint64(1));
    QCOMPARE(h.minMs(), 2500.0);
    QCOMPARE(h.maxMs(), 2500.0);
    QCOMPARE(h.avgMs(), 2500.0);
    // 溢出桶直接返回精确最大值
    QCOMPARE(h.percentile(0.95), 2500.0);
    QCOMPARE(h.percentile(0.99), 2500.0);
    QCOMPARE(h.toStat().p95, 2500.0);
    QCOMPARE(h.toStat().p99, 2500.0);

    MetricHistogram m;
    m.add(1.0);
    m.add(2500.0);
    QCOMPARE(m.count(), quint64(2));
    QCOMPARE(m.minMs(), 1.0);
    QCOMPARE(m.maxMs(), 2500.0);
    QCOMPARE(m.avgMs(), 1250.5);
    const double p50 = m.percentile(0.5);
    QVERIFY(p50 >= 1.0 - 1e-9 && p50 <= 1.1 + 1e-9);
    QCOMPARE(m.percentile(0.99), 2500.0);

    // 2000.0 ms 起进溢出桶
    MetricHistogram edge;
    edge.add(1999.95);
    edge.add(2000.0);
    QCOMPARE(edge.count(), quint64(2));
    QCOMPARE(edge.percentile(0.99), 2000.0);
    QCOMPARE(edge.percentile(0.95), 2000.0);
}

void TestStats::accumulatorCountsAndStats()
{
    StatsAccumulator acc;

    FrameRecord a = makeFrame(0, 1, 1, 1, 0x0000, 2, FrameResult::Ok);
    a.wallMsAtT0 = 1000;
    a.sendMs = 0.2;
    a.slaveDelayMs = 1.0;
    a.responseMs = 1.5;
    a.e2eMs = 1.7;
    a.regs = {0x1111, 0x2222};
    acc.addFrame(a);

    FrameRecord b = makeFrame(0, 2, 2, 1, 0x0000, 2, FrameResult::Ok);
    b.wallMsAtT0 = 2000;
    b.suspicious = true;
    b.sendMs = 0.4;
    b.slaveDelayMs = 2.0;
    b.responseMs = 2.5;
    b.e2eMs = 2.9;
    b.regs = {0x3333, 0x4444};
    acc.addFrame(b);

    FrameRecord t = makeFrame(0, 3, 3, 1, 0x0000, 2, FrameResult::Timeout);
    t.wallMsAtT0 = 3000; // 失败帧不应覆盖 lastOkWallMs / lastRegs
    t.t2Ns = -1;
    t.slaveDelayMs = -1.0;
    t.responseMs = 20.0;
    t.e2eMs = 20.1;
    acc.addFrame(t);

    FrameRecord c = makeFrame(1, 4, 3, 2, 0x0010, 2, FrameResult::CrcError);
    acc.addFrame(c);

    FrameRecord e = makeFrame(0, 5, 4, 1, 0x0000, 2, FrameResult::ExceptionCode);
    e.exceptionCode = 0x02;
    acc.addFrame(e);

    FrameRecord f = makeFrame(1, 6, 4, 2, 0x0010, 2, FrameResult::FrameError);
    acc.addFrame(f);

    FrameRecord g = makeFrame(1, 7, 5, 2, 0x0010, 2, FrameResult::Ok);
    g.wallMsAtT0 = 4000;
    g.suspicious = true;
    g.regs = {0xBEEF};
    acc.addFrame(g);

    const Snapshot snap = acc.snapshot();
    QCOMPARE(snap.frames, quint64(7));

    // 段1：2 成功 / 1 超时 / 1 异常码 / 1 可疑；耗时分布只看成功帧
    const SegmentSnapshot& s0 = snap.seg[0];
    QCOMPARE(s0.ok, quint64(2));
    QCOMPARE(s0.timeout, quint64(1));
    QCOMPARE(s0.crc, quint64(0));
    QCOMPARE(s0.exception, quint64(1));
    QCOMPARE(s0.frameErr, quint64(0));
    QCOMPARE(s0.suspicious, quint64(1));
    QCOMPARE(s0.lastExceptionCode, quint64(0x02));
    QCOMPARE(s0.send.n, quint64(2));
    QCOMPARE(s0.send.min, 0.2);
    QCOMPARE(s0.send.max, 0.4);
    QVERIFY(std::fabs(s0.send.avg - 0.3) < 1e-12);
    QCOMPARE(s0.slaveDelay.n, quint64(2));
    QCOMPARE(s0.response.n, quint64(2));
    QCOMPARE(s0.e2e.n, quint64(2));
    QCOMPARE(s0.response.min, 1.5);
    QCOMPARE(s0.response.max, 2.5);
    QVERIFY(s0.hasData);
    QCOMPARE(s0.lastOkWallMs, qint64(2000));
    // 段1 最近一帧是异常码帧 e（seq 5）：最近结果/时刻/耗时按最近一帧取
    QVERIFY(s0.lastResult == FrameResult::ExceptionCode);
    QCOMPARE(s0.lastResponseMs, 2.1);
    QCOMPARE(s0.lastRegs.size(), 2);
    QCOMPARE(s0.lastRegs.at(0), quint16(0x3333));
    QCOMPARE(s0.lastRegs.at(1), quint16(0x4444));
    QCOMPARE(s0.lastStartReg, quint16(0x0000));
    QCOMPARE(s0.lastFrameWallMs, qint64(1790000000000));

    // 段2：1 成功 / 1 CRC 错 / 1 帧错 / 1 可疑
    const SegmentSnapshot& s1 = snap.seg[1];
    QCOMPARE(s1.ok, quint64(1));
    QCOMPARE(s1.timeout, quint64(0));
    QCOMPARE(s1.crc, quint64(1));
    QCOMPARE(s1.exception, quint64(0));
    QCOMPARE(s1.frameErr, quint64(1));
    QCOMPARE(s1.suspicious, quint64(1));
    QCOMPARE(s1.send.n, quint64(1));
    QCOMPARE(s1.slaveDelay.n, quint64(1));
    QCOMPARE(s1.response.n, quint64(1));
    QCOMPARE(s1.e2e.n, quint64(1));
    QVERIFY(s1.hasData);
    QCOMPARE(s1.lastOkWallMs, qint64(4000));
    QCOMPARE(s1.lastRegs.size(), 1);
    QCOMPARE(s1.lastRegs.at(0), quint16(0xBEEF));
    QCOMPARE(s1.lastStartReg, quint16(0x0010));
    QVERIFY(s1.lastResult == FrameResult::Ok);

    // 合计行 = 段1 + 段2 计数
    const SegmentSnapshot& tot = snap.total;
    QCOMPARE(tot.ok, quint64(3));
    QCOMPARE(tot.timeout, quint64(1));
    QCOMPARE(tot.crc, quint64(1));
    QCOMPARE(tot.exception, quint64(1));
    QCOMPARE(tot.frameErr, quint64(1));
    QCOMPARE(tot.suspicious, quint64(2));
    QVERIFY(tot.hasData);

    // reset 后清零
    acc.reset();
    const Snapshot empty = acc.snapshot();
    QCOMPARE(empty.frames, quint64(0));
    QCOMPARE(empty.seg[0].ok, quint64(0));
    QCOMPARE(empty.seg[0].send.n, quint64(0));
    QVERIFY(!empty.seg[0].hasData);
    QVERIFY(!empty.total.hasData);
}

void TestStats::accumulatorRoundOverrunTolerance()
{
    StatsAccumulator acc;
    // 首帧 interval=-1：不计间隔直方图、不计超拍；单帧时长照加
    acc.addCadence(-1.0, 8.0, 20);
    Snapshot s = acc.snapshot();
    QCOMPARE(s.cadence.frames, quint64(1));
    QCOMPARE(s.cadence.overrun, quint64(0));
    QCOMPARE(s.cadence.interval.n, quint64(0));
    QCOMPARE(s.cadence.duration.n, quint64(1));
    QCOMPARE(s.cadence.duration.min, 8.0);
    QCOMPARE(s.cadence.lastIntervalMs, -1.0);

    // = target + 0.5：不算超拍
    acc.addCadence(20.5, 8.0, 20);
    // > target + 0.5：算超拍
    acc.addCadence(20.501, 8.0, 20);
    // 略小于阈值：不算
    acc.addCadence(20.4999, 8.0, 20);
    // 略低于目标也可（不小于 0 即入直方图）
    acc.addCadence(19.9, 8.0, 20);

    s = acc.snapshot();
    QCOMPARE(s.cadence.frames, quint64(5));
    QCOMPARE(s.cadence.overrun, quint64(1));
    QCOMPARE(s.cadence.interval.n, quint64(4));
    QCOMPARE(s.cadence.duration.n, quint64(5));
    QCOMPARE(s.cadence.interval.min, 19.9);
    QCOMPARE(s.cadence.interval.max, 20.501);
    QCOMPARE(s.cadence.lastIntervalMs, 19.9);
}

void TestStats::ringBufferCoverage()
{
    PollConfig cfg = defaultPollConfig();
    cfg.serial.portName = QStringLiteral("FAKE");
    cfg.targetPeriodMs = 10;
    cfg.timeoutMs = 50;
    cfg.seg[0].enabled = true;
    cfg.seg[1].enabled = false;

    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    fake->defaultBehavior = FakeTransport::okBehavior(1);
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));
    engine.setRecordCapacity(5);

    engine.start(cfg);
    QTest::qWait(150);
    engine.requestStop();
    QVERIFY(engine.wait(3000));

    const QVector<FrameRecord> recs = engine.takeRecords();
    const Snapshot snap = engine.snapshot();

    QVERIFY(snap.frames > 5);
    QVERIFY(recs.size() == 5);
    QCOMPARE(snap.recordCount, quint64(5));
    QCOMPARE(snap.recordCapacity, quint64(5));
    // 环形缓冲只保留最新 5 条：序号应连续且最后一条 == 总帧数
    QCOMPARE(recs.last().seq, snap.frames);
    QCOMPARE(recs.first().seq, snap.frames - 4);
    for (int i = 1; i < recs.size(); ++i)
        QCOMPARE(recs.at(i).seq, recs.at(i - 1).seq + 1);

    // clearStats 后计数与记录清零
    engine.clearStats();
    const Snapshot cleared = engine.snapshot();
    QCOMPARE(cleared.frames, quint64(0));
    QCOMPARE(cleared.recordCount, quint64(0));
    QCOMPARE(cleared.seg[0].ok, quint64(0));
    QVERIFY(engine.takeRecords().isEmpty());
}

void TestStats::csvExportDetailAndSummary()
{
    ScratchDir dir;
    QVERIFY(QDir(dir.path).exists());

    const qint64 baseT0 = 5000000000LL;
    const qint64 wall1 = 1790000000123LL;
    const qint64 wall2 = 1790000000143LL;
    const qint64 wall3 = 1790000000163LL;

    FrameRecord r1;
    r1.seq = 1;
    r1.round = 1;
    r1.segIndex = 0;
    r1.slaveAddr = 1;
    r1.startReg = 0x0000;
    r1.regCount = 2;
    r1.t0Ns = baseT0;
    r1.t1Ns = baseT0 + 100000;
    r1.t2Ns = baseT0 + 3100000;
    r1.t3Ns = baseT0 + 3200000;
    r1.wallMsAtT0 = wall1;
    r1.frameIntervalMs = -1.0;
    r1.sendMs = 0.1;
    r1.slaveDelayMs = 3.0;
    r1.responseMs = 3.1;
    r1.e2eMs = 3.2;
    r1.result = FrameResult::Ok;
    r1.regs = {0x08FD, 0xFFFF};

    FrameRecord r2;
    r2.seq = 2;
    r2.round = 2;
    r2.segIndex = 0;
    r2.slaveAddr = 1;
    r2.startReg = 0x0000;
    r2.regCount = 2;
    r2.t0Ns = baseT0 + 20000000;
    r2.t1Ns = baseT0 + 20100000;
    r2.t2Ns = -1;
    r2.t3Ns = baseT0 + 40100000;
    r2.wallMsAtT0 = wall2;
    r2.frameIntervalMs = 20.0;
    r2.sendMs = 0.1;
    r2.slaveDelayMs = -1.0;
    r2.responseMs = 20.0;
    r2.e2eMs = 20.1;
    r2.result = FrameResult::Timeout;

    FrameRecord r3;
    r3.seq = 3;
    r3.round = 2;
    r3.segIndex = 1;
    r3.slaveAddr = 1;
    r3.startReg = 0x0010;
    r3.regCount = 2;
    r3.t0Ns = baseT0 + 22000000;
    r3.t1Ns = baseT0 + 22100000;
    r3.t2Ns = baseT0 + 24100000;
    r3.t3Ns = baseT0 + 24200000;
    r3.wallMsAtT0 = wall3;
    r3.frameIntervalMs = 20.0;
    r3.sendMs = 0.1;
    r3.slaveDelayMs = 2.0;
    r3.responseMs = 2.1;
    r3.e2eMs = 2.2;
    r3.result = FrameResult::ExceptionCode;
    r3.exceptionCode = 0x02;

    StatsAccumulator acc;
    acc.addFrame(r1);
    acc.addFrame(r2);
    acc.addFrame(r3);
    acc.addCadence(-1.0, 3.2, 20);
    acc.addCadence(20.0, 2.2, 20);

    Snapshot snap = acc.snapshot();
    snap.frames = 3;
    snap.recordCount = 3;
    snap.recordCapacity = 100000;
    snap.running = false;
    snap.firstT0Ns = baseT0;
    snap.runStartWallMs = wall1;
    snap.runElapsedMs = 100.0;
    PollConfig cfg = defaultPollConfig();
    cfg.serial.portName = QStringLiteral("COM_TEST");
    cfg.serial.baudRate = 115200;
    cfg.targetPeriodMs = 20;
    cfg.timeoutMs = 20;
    cfg.seg[0].enabled = true;
    cfg.seg[0].regCount = 2;
    cfg.seg[1].enabled = true;
    cfg.seg[1].regCount = 2;
    snap.config = cfg;

    const QString detailPath = dir.filePath(QStringLiteral("modbus.csv"));
    const CsvExportResult res = CsvExporter::exportAll(detailPath, {r1, r2, r3}, snap);
    QVERIFY2(res.ok, qPrintable(res.error));
    QCOMPARE(res.detailPath, detailPath);
    QCOMPARE(res.summaryPath, dir.filePath(QStringLiteral("modbus_summary.csv")));
    QVERIFY(QFile::exists(res.detailPath));
    QVERIFY(QFile::exists(res.summaryPath));

    // ---- 帧明细 ----
    QFile df(res.detailPath);
    QVERIFY(df.open(QIODevice::ReadOnly));
    const QByteArray dRaw = df.readAll();
    df.close();
    QVERIFY(dRaw.size() > 3);
    QCOMPARE(quint8(dRaw.at(0)), quint8(0xEF));
    QCOMPARE(quint8(dRaw.at(1)), quint8(0xBB));
    QCOMPARE(quint8(dRaw.at(2)), quint8(0xBF));
    QVERIFY(dRaw.endsWith("\r\n"));
    // 不含裸 LF
    const QByteArray dNoCrlf = QByteArray(dRaw).replace("\r\n", "");
    QVERIFY(!dNoCrlf.contains('\n'));
    QVERIFY(!dNoCrlf.contains('\r'));

    const QString dText = QString::fromUtf8(dRaw.mid(3));
    const QStringList dLines = dText.split(QStringLiteral("\r\n"), Qt::SkipEmptyParts);
    QCOMPARE(dLines.size(), 4); // 表头 + 3 帧

    const QStringList expectedHeader = {
        QStringLiteral("序号"), QStringLiteral("轮次"), QStringLiteral("段"),
        QStringLiteral("从站地址"), QStringLiteral("起始寄存器"), QStringLiteral("寄存器数量"),
        QStringLiteral("本地时间(t0)"),
        QStringLiteral("t0相对(ms)"), QStringLiteral("t1(ms)"), QStringLiteral("t2(ms)"), QStringLiteral("t3(ms)"),
        QStringLiteral("发送耗时(ms)"), QStringLiteral("从站响应延时(ms)"),
        QStringLiteral("报文响应时长(ms)"), QStringLiteral("端到端往返(ms)"),
        QStringLiteral("帧间隔(ms)"), QStringLiteral("结果"), QStringLiteral("异常码"),
        QStringLiteral("可疑"), QStringLiteral("寄存器值"), QStringLiteral("浮点值"),
        QStringLiteral("类型"), QStringLiteral("请求报文(HEX)"), QStringLiteral("响应报文(HEX)")
    };
    const QStringList header = dLines.at(0).split(QLatin1Char(','));
    QCOMPARE(header, expectedHeader);

    auto localTime = [](qint64 ms) {
        return QDateTime::fromMSecsSinceEpoch(ms).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    };

    const QStringList row1 = dLines.at(1).split(QLatin1Char(','));
    QCOMPARE(row1.size(), 24);
    QCOMPARE(row1.at(0), QStringLiteral("1"));
    QCOMPARE(row1.at(1), QStringLiteral("1"));
    QCOMPARE(row1.at(2), QStringLiteral("1"));
    QCOMPARE(row1.at(3), QStringLiteral("1"));
    QCOMPARE(row1.at(4), QStringLiteral("0x0000"));
    QCOMPARE(row1.at(5), QStringLiteral("2"));
    QCOMPARE(row1.at(6), localTime(wall1));
    QCOMPARE(row1.at(7), QStringLiteral("0.000"));
    QCOMPARE(row1.at(8), QStringLiteral("0.100"));
    QCOMPARE(row1.at(9), QStringLiteral("3.100"));
    QCOMPARE(row1.at(10), QStringLiteral("3.200"));
    QCOMPARE(row1.at(11), QStringLiteral("0.100"));
    QCOMPARE(row1.at(12), QStringLiteral("3.000"));
    QCOMPARE(row1.at(13), QStringLiteral("3.100"));
    QCOMPARE(row1.at(14), QStringLiteral("3.200"));
    QCOMPARE(row1.at(15), QString()); // 首轮周期留空
    QCOMPARE(row1.at(16), QStringLiteral("成功"));
    QCOMPARE(row1.at(17), QString());
    QCOMPARE(row1.at(18), QStringLiteral("0"));
    QCOMPARE(row1.at(19), QStringLiteral("2301 65535"));
    QCOMPARE(row1.at(20), QStringLiteral("1.528707e-33"));
    QCOMPARE(row1.at(21), QStringLiteral("常规"));
    QCOMPARE(row1.at(22), QString());
    QCOMPARE(row1.at(23), QString());

    const QStringList row2 = dLines.at(2).split(QLatin1Char(','));
    QCOMPARE(row2.size(), 24);
    QCOMPARE(row2.at(0), QStringLiteral("2"));
    QCOMPARE(row2.at(1), QStringLiteral("2"));
    QCOMPARE(row2.at(2), QStringLiteral("1"));
    QCOMPARE(row2.at(4), QStringLiteral("0x0000"));
    QCOMPARE(row2.at(6), localTime(wall2));
    QCOMPARE(row2.at(7), QStringLiteral("20.000"));
    QCOMPARE(row2.at(8), QStringLiteral("20.100"));
    QCOMPARE(row2.at(9), QString()); // 超时 t2 无效留空
    QCOMPARE(row2.at(10), QStringLiteral("40.100"));
    QCOMPARE(row2.at(11), QStringLiteral("0.100"));
    QCOMPARE(row2.at(12), QString()); // 从站响应延时无效留空
    QCOMPARE(row2.at(13), QStringLiteral("20.000"));
    QCOMPARE(row2.at(14), QStringLiteral("20.100"));
    QCOMPARE(row2.at(15), QStringLiteral("20.000"));
    QCOMPARE(row2.at(16), QStringLiteral("超时"));
    QCOMPARE(row2.at(17), QString());
    QCOMPARE(row2.at(18), QStringLiteral("0"));
    QCOMPARE(row2.at(19), QString());
    QCOMPARE(row2.at(20), QString());

    const QStringList row3 = dLines.at(3).split(QLatin1Char(','));
    QCOMPARE(row3.size(), 24);
    QCOMPARE(row3.at(0), QStringLiteral("3"));
    QCOMPARE(row3.at(1), QStringLiteral("2"));
    QCOMPARE(row3.at(2), QStringLiteral("2"));
    QCOMPARE(row3.at(4), QStringLiteral("0x0010"));
    QCOMPARE(row3.at(6), localTime(wall3));
    QCOMPARE(row3.at(7), QStringLiteral("22.000"));
    QCOMPARE(row3.at(8), QStringLiteral("22.100"));
    QCOMPARE(row3.at(9), QStringLiteral("24.100"));
    QCOMPARE(row3.at(10), QStringLiteral("24.200"));
    QCOMPARE(row3.at(11), QStringLiteral("0.100"));
    QCOMPARE(row3.at(12), QStringLiteral("2.000"));
    QCOMPARE(row3.at(13), QStringLiteral("2.100"));
    QCOMPARE(row3.at(14), QStringLiteral("2.200"));
    QCOMPARE(row3.at(15), QStringLiteral("20.000"));
    QCOMPARE(row3.at(16), QStringLiteral("异常码"));
    QCOMPARE(row3.at(17), QStringLiteral("0x02"));
    QCOMPARE(row3.at(18), QStringLiteral("0"));
    QCOMPARE(row3.at(19), QString());
    QCOMPARE(row3.at(20), QString());

    // ---- 汇总 ----
    QFile sf(res.summaryPath);
    QVERIFY(sf.open(QIODevice::ReadOnly));
    const QByteArray sRaw = sf.readAll();
    sf.close();
    QVERIFY(sRaw.size() > 3);
    QCOMPARE(quint8(sRaw.at(0)), quint8(0xEF));
    QCOMPARE(quint8(sRaw.at(1)), quint8(0xBB));
    QCOMPARE(quint8(sRaw.at(2)), quint8(0xBF));
    QVERIFY(sRaw.endsWith("\r\n"));
    const QByteArray sNoCrlf = QByteArray(sRaw).replace("\r\n", "");
    QVERIFY(!sNoCrlf.contains('\n'));

    const QString sText = QString::fromUtf8(sRaw.mid(3));
    const QStringList sLines = sText.split(QStringLiteral("\r\n"), Qt::SkipEmptyParts);
    auto hasLine = [&sLines](const QString& l) { return sLines.contains(l); };
    auto hasPrefix = [&sLines](const QString& p) {
        for (const QString& l : sLines) {
            if (l.startsWith(p))
                return true;
        }
        return false;
    };

    QVERIFY(hasLine(QStringLiteral("[运行]")));
    QVERIFY(hasLine(QStringLiteral("[帧计数]")));
    QVERIFY(hasLine(QStringLiteral("[耗时(ms)]")));
    QVERIFY(hasLine(QStringLiteral("运行开始本地时间,%1").arg(localTime(wall1))));
    QVERIFY(hasLine(QStringLiteral("串口,COM_TEST")));
    QVERIFY(hasLine(QStringLiteral("波特率,115200")));
    QVERIFY(hasLine(QStringLiteral("校验,无")));
    QVERIFY(hasLine(QStringLiteral("停止位,1")));
    QVERIFY(hasLine(QStringLiteral("目标周期-单帧(ms),20")));
    QVERIFY(hasLine(QStringLiteral("响应超时-单帧(ms),20")));
    QVERIFY(hasLine(QStringLiteral("段1,启用 从站=1 起始寄存器=0x0000 数量=2")));
    QVERIFY(hasLine(QStringLiteral("段2,启用 从站=1 起始寄存器=0x0010 数量=2")));
    QVERIFY(hasLine(QStringLiteral("总帧次,2")));
    QVERIFY(hasLine(QStringLiteral("超拍次数,0")));
    QVERIFY(hasLine(QStringLiteral("超拍比例(%),0.000")));
    QVERIFY(hasLine(QStringLiteral("运行时长(ms),100.000")));

    QVERIFY(hasLine(QStringLiteral("范围,成功,超时,CRC错,异常码,帧错,可疑,成功率(%)")));
    QVERIFY(hasLine(QStringLiteral("段1,1,1,0,0,0,0,50.000")));
    QVERIFY(hasLine(QStringLiteral("段2,0,0,0,1,0,0,0.000")));
    QVERIFY(hasLine(QStringLiteral("合计,1,1,0,1,0,0,33.333")));

    QVERIFY(hasLine(QStringLiteral("指标,样本数,最小,平均,最大,P95,P99")));
    QVERIFY(hasPrefix(QStringLiteral("段1·发送耗时,1,0.100,0.100,0.100,")));
    QVERIFY(hasPrefix(QStringLiteral("段1·从站响应延时,1,3.000,3.000,3.000,")));
    QVERIFY(hasPrefix(QStringLiteral("段1·报文响应时长,1,3.100,3.100,3.100,")));
    QVERIFY(hasPrefix(QStringLiteral("段1·端到端往返,1,3.200,3.200,3.200,")));
    QVERIFY(hasLine(QStringLiteral("段2·发送耗时,0,,,,,")));
    QVERIFY(hasLine(QStringLiteral("段2·从站响应延时,0,,,,,")));
    QVERIFY(hasPrefix(QStringLiteral("帧·实际间隔,1,20.000,20.000,20.000,")));
    QVERIFY(hasPrefix(QStringLiteral("帧·单帧时长,2,")));
    QVERIFY(hasLine(QStringLiteral("插入包总数,0")));
    QVERIFY(hasLine(QStringLiteral("[插入包]")));
    QVERIFY(hasLine(QStringLiteral("插入,0,0,0,0,0,0,")));
    QVERIFY(hasLine(QStringLiteral("插入·发送耗时,0,,,,,")));
    QVERIFY(hasLine(QStringLiteral("插入·从站响应延时,0,,,,,")));
    QVERIFY(hasLine(QStringLiteral("插入·报文响应时长,0,,,,,")));
    QVERIFY(hasLine(QStringLiteral("插入·端到端往返,0,,,,,")));
}

void TestStats::accumulatorInsertSeparate()
{
    StatsAccumulator acc;

    FrameRecord reg = makeFrame(0, 1, 1, 1, 0x0000, 2, FrameResult::Ok);
    reg.sendMs = 0.2;
    reg.slaveDelayMs = 1.0;
    reg.responseMs = 1.5;
    reg.e2eMs = 1.7;
    reg.regs = {0x1111, 0x2222};
    acc.addFrame(reg);
    acc.addCadence(-1.0, 1.7, 20);

    FrameRecord ins = makeFrame(0, 2, 1, 2, 0x0100, 2, FrameResult::Ok);
    ins.kind = FrameKind::Insert;
    ins.insertIndex = 1;
    ins.triggerFrame = 1;
    ins.frameIntervalMs = -1.0;
    ins.requestRaw = QByteArray::fromHex("020301000002");
    ins.responseRaw = QByteArray::fromHex("02030412345678");
    ins.sendMs = 0.3;
    ins.slaveDelayMs = 2.0;
    ins.responseMs = 2.4;
    ins.e2eMs = 2.7;
    acc.addFrame(ins);

    FrameRecord insTimeout = makeFrame(0, 3, 2, 2, 0x0100, 2, FrameResult::Timeout);
    insTimeout.kind = FrameKind::Insert;
    insTimeout.insertIndex = 0;
    insTimeout.triggerFrame = 2;
    insTimeout.t2Ns = -1;
    insTimeout.slaveDelayMs = -1.0;
    insTimeout.requestRaw = QByteArray::fromHex("020301000002");
    acc.addFrame(insTimeout);

    const Snapshot s = acc.snapshot();
    // 常规统计只含常规帧
    QCOMPARE(s.frames, quint64(1));
    QCOMPARE(s.seg[0].ok, quint64(1));
    QCOMPARE(s.total.ok, quint64(1));
    QCOMPARE(s.cadence.frames, quint64(1));
    // 插入单列统计
    QCOMPARE(s.inserted.ok, quint64(1));
    QCOMPARE(s.inserted.timeout, quint64(1));
    QCOMPARE(s.inserted.response.n, quint64(1));
    QCOMPARE(s.inserted.send.n, quint64(1));
    QCOMPARE(s.inserted.response.min, 2.4);
    QCOMPARE(s.inserted.lastResult, FrameResult::Timeout);
    QCOMPARE(s.inserted.lastInsertIndex, quint8(0));
    QCOMPARE(s.inserted.lastTriggerFrame, quint64(2));
    QCOMPARE(s.inserted.lastRequestRaw, QByteArray::fromHex("020301000002"));
    QCOMPARE(s.inserted.lastResponseRaw, QByteArray());

    // reset 后插入统计清零
    acc.reset();
    const Snapshot e = acc.snapshot();
    QCOMPARE(e.inserted.ok, quint64(0));
    QCOMPARE(e.inserted.timeout, quint64(0));
    QCOMPARE(e.inserted.lastFrameWallMs, qint64(-1));
    QVERIFY(e.inserted.lastRequestRaw.isEmpty());
}

void TestStats::csvInsertRowAndSummary()
{
    ScratchDir dir;
    const qint64 baseT0 = 5000000000LL;
    const qint64 wall1 = 1790000000123LL;

    FrameRecord r1 = makeFrame(0, 1, 1, 1, 0x0000, 2, FrameResult::Ok);
    r1.t0Ns = baseT0;
    r1.t1Ns = baseT0 + 100000;
    r1.t2Ns = baseT0 + 3100000;
    r1.t3Ns = baseT0 + 3200000;
    r1.wallMsAtT0 = wall1;
    r1.sendMs = 0.1;
    r1.slaveDelayMs = 3.0;
    r1.responseMs = 3.1;
    r1.e2eMs = 3.2;
    r1.regs = {0x08FD, 0xFFFF};

    FrameRecord ins = makeFrame(0, 2, 1, 2, 0x0100, 2, FrameResult::Ok);
    ins.kind = FrameKind::Insert;
    ins.insertIndex = 1; // 插入#2
    ins.triggerFrame = 4;
    ins.t0Ns = baseT0 + 20000000;
    ins.t1Ns = baseT0 + 20100000;
    ins.t2Ns = baseT0 + 22100000;
    ins.t3Ns = baseT0 + 22200000;
    ins.wallMsAtT0 = wall1 + 20;
    ins.frameIntervalMs = -1.0;
    ins.sendMs = 0.1;
    ins.slaveDelayMs = 2.0;
    ins.responseMs = 2.1;
    ins.e2eMs = 2.2;
    ins.requestRaw = QByteArray::fromHex("020301000002");
    ins.responseRaw = QByteArray::fromHex("02030412345678");
    ins.regs = {0x1234, 0x5678};

    StatsAccumulator acc;
    acc.addFrame(r1);
    acc.addFrame(ins);
    acc.addCadence(-1.0, 3.2, 20);
    Snapshot snap = acc.snapshot();
    snap.frames = 2;
    snap.recordCount = 2;
    snap.recordCapacity = 100000;
    snap.firstT0Ns = baseT0;
    snap.runStartWallMs = wall1;
    snap.runElapsedMs = 100.0;
    PollConfig cfg = defaultPollConfig();
    cfg.serial.portName = QStringLiteral("COM_TEST");
    cfg.insert[1].enabled = true;
    cfg.insert[1].triggerFrame = 4;
    cfg.insert[1].request = QByteArray::fromHex("020301000002");
    snap.config = cfg;

    const QString detailPath = dir.filePath(QStringLiteral("insert.csv"));
    const CsvExportResult res = CsvExporter::exportAll(detailPath, {r1, ins}, snap);
    QVERIFY2(res.ok, qPrintable(res.error));

    QFile df(res.detailPath);
    QVERIFY(df.open(QIODevice::ReadOnly));
    const QStringList dLines = QString::fromUtf8(df.readAll().mid(3)).split(QStringLiteral("\r\n"), Qt::SkipEmptyParts);
    df.close();
    QCOMPARE(dLines.size(), 3);
    const QStringList row2 = dLines.at(2).split(QLatin1Char(','));
    QCOMPARE(row2.size(), 24);
    QCOMPARE(row2.at(0), QStringLiteral("2"));
    QCOMPARE(row2.at(1), QStringLiteral("1"));
    QCOMPARE(row2.at(2), QString()); // 插入行无段号
    QCOMPARE(row2.at(3), QStringLiteral("2"));
    QCOMPARE(row2.at(4), QString()); // 插入行无起始寄存器列
    QCOMPARE(row2.at(5), QString());
    QCOMPARE(row2.at(16), QStringLiteral("成功"));
    QCOMPARE(row2.at(18), QStringLiteral("0"));
    QCOMPARE(row2.at(19), QStringLiteral("4660 22136"));
    QCOMPARE(row2.at(20), QStringLiteral("5.690457e-28"));
    QCOMPARE(row2.at(21), QStringLiteral("插入#2"));
    QCOMPARE(row2.at(22), QStringLiteral("02 03 01 00 00 02"));
    QCOMPARE(row2.at(23), QStringLiteral("02 03 04 12 34 56 78"));

    QFile sf(res.summaryPath);
    QVERIFY(sf.open(QIODevice::ReadOnly));
    const QStringList sLines = QString::fromUtf8(sf.readAll().mid(3)).split(QStringLiteral("\r\n"), Qt::SkipEmptyParts);
    sf.close();
    auto hasLine = [&sLines](const QString& l) { return sLines.contains(l); };
    auto hasPrefix = [&sLines](const QString& p) {
        for (const QString& l : sLines) {
            if (l.startsWith(p))
                return true;
        }
        return false;
    };
    QVERIFY(hasLine(QStringLiteral("插入规则2,启用 第4个常规帧后 报文=02 03 01 00 00 02")));
    QVERIFY(hasLine(QStringLiteral("插入包总数,1")));
    QVERIFY(hasLine(QStringLiteral("插入,1,0,0,0,0,0,100.000")));
    QVERIFY(hasPrefix(QStringLiteral("插入·发送耗时,1,0.100,0.100,0.100,")));
    QVERIFY(hasPrefix(QStringLiteral("插入·报文响应时长,1,2.100,2.100,2.100,")));
}

void TestStats::csvExportErrorPaths()
{
    QCOMPARE(CsvExporter::summaryPathFor(QStringLiteral("C:/tmp/a/b.csv")),
             QStringLiteral("C:/tmp/a/b_summary.csv"));
    QCOMPARE(CsvExporter::summaryPathFor(QStringLiteral("C:/tmp/a/b.CSV")),
             QStringLiteral("C:/tmp/a/b_summary.csv"));
    QCOMPARE(CsvExporter::summaryPathFor(QStringLiteral("C:/tmp/a/b")),
             QStringLiteral("C:/tmp/a/b_summary.csv"));

    ScratchDir dir;
    QVERIFY(QDir(dir.path).exists());
    Snapshot snap;
    snap.config = defaultPollConfig();
    const QString badPath = dir.filePath(QStringLiteral("no_such_dir/out.csv"));
    const CsvExportResult res = CsvExporter::exportAll(badPath, {}, snap);
    QVERIFY(!res.ok);
    QVERIFY(!res.error.isEmpty());
    QVERIFY(!QFile::exists(badPath));
}

QTEST_GUILESS_MAIN(TestStats)
#include "test_stats.moc"
