#include "FakeTransport.h"
#include "engine/PollEngine.h"

#include <QtTest>

#include <algorithm>
#include <cmath>
#include <memory>

namespace {

double nsToMs(qint64 ns)
{
    return double(ns) / 1000000.0;
}

PollConfig twoSegConfig(int targetMs, int timeoutMs)
{
    PollConfig cfg = defaultPollConfig();
    cfg.serial.portName = QStringLiteral("FAKE");
    cfg.serial.baudRate = 115200;
    cfg.targetPeriodMs = targetMs;
    cfg.timeoutMs = timeoutMs;
    cfg.seg[0].enabled = true;
    cfg.seg[0].slaveAddr = 1;
    cfg.seg[0].startReg = 0x0000;
    cfg.seg[0].regCount = 10;
    cfg.seg[1].enabled = true;
    cfg.seg[1].slaveAddr = 1;
    cfg.seg[1].startReg = 0x0010;
    cfg.seg[1].regCount = 10;
    return cfg;
}

} // namespace

class TestEngine : public QObject {
    Q_OBJECT
private slots:
    void period20msTwoSegments();
    void stopAndWaitOnSlowSlave();
    void timeoutAndSuspicious();
    void exceptionAndCrcError();
    void frameErrors();
    void stopLimitAndRestartResets();
    void writeErrorEmitsRunError();
    void openFailureEmitsStopped();
    void insertFrameAfterRegularFrame();
    void insertOrderOneShotAndReset();
    void insertFailureKeepsRegularStatsClean();
};

void TestEngine::period20msTwoSegments()
{
    const PollConfig cfg = twoSegConfig(20, 20);

    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    fake->defaultBehavior = FakeTransport::okBehavior(3, 0x1000);
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));

    QSignalSpy startedSpy(&engine, &PollEngine::started);
    QSignalSpy stoppedSpy(&engine, &PollEngine::stopped);
    engine.start(cfg);
    QTest::qWait(1200);
    engine.requestStop();
    QVERIFY(engine.wait(3000));

    QCOMPARE(startedSpy.count(), 1);
    QCOMPARE(stoppedSpy.count(), 1);
    QVERIFY(!engine.isRunning());
    QCOMPARE(fake->openCount, 1);
    QVERIFY(fake->closeCount >= 1);

    const QVector<FrameRecord> recs = engine.takeRecords();
    const Snapshot snap = engine.snapshot();

    QVERIFY2(snap.cadence.frames >= 20, qPrintable(QStringLiteral("帧数过少：%1").arg(snap.cadence.frames)));
    QCOMPARE(snap.frames, quint64(recs.size()));
    QCOMPARE(snap.seg[0].ok + snap.seg[1].ok, snap.frames);

    // 记录顺序：段1 → 段2，轮次与序号递增
    const qint64 t35Ns = qint64(std::llround(t35MsForBaud(115200) * 1000000.0));
    for (int i = 0; i < recs.size(); ++i) {
        const FrameRecord& r = recs.at(i);
        QVERIFY(r.result == FrameResult::Ok);
        QCOMPARE(r.segIndex, quint8(i % 2));
        QCOMPARE(r.startReg, quint16(i % 2 == 0 ? 0x0000 : 0x0010));
        QCOMPARE(r.seq, quint64(i + 1));
        QCOMPARE(r.round, quint64(i / 2 + 1));
        QVERIFY(r.regs.size() == 10);
        QCOMPARE(r.regs.at(0), quint16(0x1000));
        QCOMPARE(r.regs.at(9), quint16(0x1009));
        // 时标顺序与派生量一致
        QVERIFY(r.t0Ns <= r.t1Ns);
        QVERIFY(r.t1Ns <= r.t2Ns);
        QVERIFY(r.t2Ns <= r.t3Ns);
        QVERIFY(std::fabs(r.sendMs - nsToMs(r.t1Ns - r.t0Ns)) < 1e-6);
        QVERIFY(std::fabs(r.slaveDelayMs - nsToMs(r.t2Ns - r.t1Ns)) < 1e-6);
        QVERIFY(std::fabs(r.responseMs - nsToMs(r.t3Ns - r.t1Ns)) < 1e-6);
        QVERIFY(std::fabs(r.e2eMs - nsToMs(r.t3Ns - r.t0Ns)) < 1e-6);
        QVERIFY(!r.suspicious);
        // 从站响应延时 ≈ 3 ms
        QVERIFY2(r.slaveDelayMs >= 2.5 && r.slaveDelayMs < 6.0,
                 qPrintable(QString::asprintf("slaveDelay=%.3f", r.slaveDelayMs)));
        // 相邻帧间隔 ≥ T3.5
        if (i > 0) {
            const qint64 gap = r.t0Ns - recs.at(i - 1).t3Ns;
            QVERIFY2(gap >= t35Ns - 1000, qPrintable(QString::asprintf("gap=%.3f ms", nsToMs(gap))));
        }
    }

    // 单帧间隔：首帧为 -1，之后每帧（跨段/跨轮）与上一帧 t0 间隔 ≈ 20 ms；超拍按 > target+0.5 判
    QVERIFY(recs.at(0).frameIntervalMs < 0.0);
    double sumPeriod = 0.0;
    for (int i = 1; i < recs.size(); ++i) {
        const FrameRecord& r = recs.at(i);
        const double expect = nsToMs(r.t0Ns - recs.at(i - 1).t0Ns);
        QVERIFY(std::fabs(r.frameIntervalMs - expect) < 1e-6);
        sumPeriod += r.frameIntervalMs;
    }
    const double avgPeriod = sumPeriod / double(snap.cadence.interval.n);
    qInfo("20ms 目标：帧次=%llu 帧数=%llu 间隔均值=%.3f ms 最小=%.3f 最大=%.3f P95=%.3f P99=%.3f 超拍=%llu/%llu",
          (unsigned long long)snap.cadence.frames, (unsigned long long)snap.frames,
          avgPeriod, snap.cadence.interval.min, snap.cadence.interval.max,
          snap.cadence.interval.p95, snap.cadence.interval.p99,
          (unsigned long long)snap.cadence.overrun, (unsigned long long)snap.cadence.interval.n);
    QVERIFY2(std::fabs(avgPeriod - 20.0) < 1.5,
             qPrintable(QString::asprintf("间隔均值偏离 20 ms：%.3f", avgPeriod)));
    QCOMPARE(snap.cadence.interval.n, snap.cadence.frames - 1);
    QCOMPARE(snap.cadence.duration.n, snap.cadence.frames);
    // 单帧时长 ≈ 3 ms 级
    QVERIFY(snap.cadence.duration.avg > 2.5 && snap.cadence.duration.avg < 8.0);

    // 每段耗时统计只来自成功帧
    QCOMPARE(snap.seg[0].send.n, snap.seg[0].ok);
    QCOMPARE(snap.seg[0].slaveDelay.n, snap.seg[0].ok);
    QCOMPARE(snap.seg[0].response.n, snap.seg[0].ok);
    QCOMPARE(snap.seg[0].e2e.n, snap.seg[0].ok);
    QCOMPARE(snap.seg[1].response.n, snap.seg[1].ok);
    QVERIFY(snap.seg[0].hasData && snap.seg[1].hasData);
}

void TestEngine::stopAndWaitOnSlowSlave()
{
    // 假响应 30 ms > 目标周期 20 ms：必须等上一帧响应完成后才发下一帧
    PollConfig cfg = twoSegConfig(20, 100);
    cfg.seg[1].enabled = false;

    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    fake->defaultBehavior = FakeTransport::okBehavior(30, 0x2000);
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));

    engine.start(cfg);
    QTest::qWait(600);
    engine.requestStop();
    QVERIFY(engine.wait(3000));

    const QVector<FrameRecord> recs = engine.takeRecords();
    const Snapshot snap = engine.snapshot();
    QVERIFY(recs.size() >= 6);
    QVERIFY(snap.cadence.frames >= 6);

    const qint64 t35Ns = qint64(std::llround(t35MsForBaud(115200) * 1000000.0));
    for (int i = 0; i < recs.size(); ++i) {
        const FrameRecord& r = recs.at(i);
        QCOMPARE(r.segIndex, quint8(0));
        QVERIFY(r.result == FrameResult::Ok);
        QVERIFY(r.t0Ns <= r.t1Ns && r.t1Ns <= r.t2Ns && r.t2Ns <= r.t3Ns);
        QVERIFY(r.responseMs >= 29.5 && r.responseMs < 36.0);
        if (i > 0) {
            const FrameRecord& p = recs.at(i - 1);
            // 停等：本帧 t0 在前一帧 t3 之后，且间隔 ≥ T3.5
            const qint64 gap = r.t0Ns - p.t3Ns;
            QVERIFY2(gap >= t35Ns - 1000, qPrintable(QString::asprintf("gap=%.3f ms", nsToMs(gap))));
            const double expectPeriod = nsToMs(r.t0Ns - p.t0Ns);
            QVERIFY(std::fabs(r.frameIntervalMs - expectPeriod) < 1e-6);
            QVERIFY2(r.frameIntervalMs >= 31.0 && r.frameIntervalMs < 38.0,
                     qPrintable(QString::asprintf("interval=%.3f", r.frameIntervalMs)));
            QVERIFY(r.frameIntervalMs > cfg.targetPeriodMs + 0.5);
        }
    }
    const double avgPeriod = snap.cadence.interval.avg;
    qInfo("30ms 慢从站：帧次=%llu 间隔均值=%.3f ms 超拍=%llu/%llu",
          (unsigned long long)snap.cadence.frames, avgPeriod,
          (unsigned long long)snap.cadence.overrun, (unsigned long long)snap.cadence.interval.n);
    QVERIFY(snap.cadence.overrun >= snap.cadence.interval.n - 1);
    QVERIFY(std::fabs(avgPeriod - (30.0 + 1.75)) < 3.0);
}

void TestEngine::timeoutAndSuspicious()
{
    PollConfig cfg = twoSegConfig(100, 20);
    cfg.seg[1].enabled = false;

    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    // 写 1：无响应（超时）；写 2：正常响应（应标可疑）；写 3：正常；写 4：无响应；写 5：正常（可疑）
    fake->sequence = {
        FakeTransport::noResponseBehavior(),
        FakeTransport::okBehavior(2, 0x3000),
        FakeTransport::okBehavior(2, 0x3001),
        FakeTransport::noResponseBehavior(),
        FakeTransport::okBehavior(2, 0x3002),
    };
    fake->defaultBehavior = FakeTransport::okBehavior(2);
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));

    engine.start(cfg);
    for (int i = 0; i < 400 && fake->writes.size() < 6; ++i)
        QTest::qWait(10);
    engine.requestStop();
    QVERIFY(engine.wait(3000));

    const QVector<FrameRecord> recs = engine.takeRecords();
    QVERIFY(recs.size() >= 6);

    const FrameRecord& f1 = recs.at(0);
    QVERIFY(f1.result == FrameResult::Timeout);
    QVERIFY(f1.t2Ns == -1);
    QVERIFY(f1.slaveDelayMs < 0.0);
    QVERIFY(f1.t3Ns > f1.t1Ns);
    const double respMs = nsToMs(f1.t3Ns - f1.t1Ns);
    QVERIFY2(std::fabs(respMs - 20.0) < 2.0, qPrintable(QString::asprintf("timeout resp=%.3f", respMs)));
    QVERIFY(f1.e2eMs > 20.0);
    QVERIFY(!f1.suspicious);
    QVERIFY(f1.regs.isEmpty());

    const FrameRecord& f2 = recs.at(1);
    QVERIFY(f2.result == FrameResult::Ok);
    QVERIFY2(f2.suspicious, "超时后的紧接成功帧必须标可疑");
    QCOMPARE(f2.regs.at(0), quint16(0x3000));

    const FrameRecord& f3 = recs.at(2);
    QVERIFY(f3.result == FrameResult::Ok);
    QVERIFY(!f3.suspicious);

    const FrameRecord& f4 = recs.at(3);
    QVERIFY(f4.result == FrameResult::Timeout);
    QVERIFY(!f4.suspicious);

    const FrameRecord& f5 = recs.at(4);
    QVERIFY(f5.result == FrameResult::Ok);
    QVERIFY(f5.suspicious);
    QCOMPARE(f5.regs.at(0), quint16(0x3002));

    const FrameRecord& f6 = recs.at(5);
    QVERIFY(f6.result == FrameResult::Ok);
    QVERIFY(!f6.suspicious);

    QVERIFY(fake->purgeCount >= 2);

    const Snapshot snap = engine.snapshot();
    QVERIFY(snap.seg[0].timeout >= 2);
    QVERIFY(snap.seg[0].suspicious >= 2);
    QCOMPARE(snap.seg[0].response.n, snap.seg[0].ok);
    QVERIFY(snap.seg[1].ok == 0 && snap.seg[1].timeout == 0 && snap.seg[1].response.n == 0);

    // 超时后的下一帧 t0 ≥ t3 + T3.5
    const qint64 t35Ns = qint64(std::llround(t35MsForBaud(115200) * 1000000.0));
    QVERIFY(f2.t0Ns - f1.t3Ns >= t35Ns - 1000);
}

void TestEngine::exceptionAndCrcError()
{
    PollConfig cfg = twoSegConfig(60, 30);
    cfg.seg[1].enabled = false;

    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    fake->sequence = {
        FakeTransport::exceptionBehavior(0x02),
        FakeTransport::okBehavior(2, 0x4000),
        FakeTransport::crcErrorBehavior(2, 0x5000),
        FakeTransport::okBehavior(2, 0x4002),
        FakeTransport::okBehavior(2, 0x4003),
    };
    fake->defaultBehavior = FakeTransport::okBehavior(2);
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));

    engine.start(cfg);
    for (int i = 0; i < 400 && fake->writes.size() < 6; ++i)
        QTest::qWait(10);
    engine.requestStop();
    QVERIFY(engine.wait(3000));

    const QVector<FrameRecord> recs = engine.takeRecords();
    QVERIFY(recs.size() >= 5);

    const FrameRecord& f1 = recs.at(0);
    QVERIFY2(f1.result == FrameResult::ExceptionCode, "应判为异常码");
    QCOMPARE(f1.exceptionCode, quint8(0x02));
    QVERIFY(f1.t2Ns > 0 && f1.t2Ns <= f1.t3Ns);
    QVERIFY(f1.regs.isEmpty());
    QVERIFY(!f1.suspicious);

    const FrameRecord& f2 = recs.at(1);
    QVERIFY(f2.result == FrameResult::Ok);
    QVERIFY2(f2.suspicious, "异常码之后的成功帧应标可疑");
    QCOMPARE(f2.regs.at(0), quint16(0x4000));

    const FrameRecord& f3 = recs.at(2);
    QVERIFY2(f3.result == FrameResult::CrcError, "坏 CRC 应归 CrcError");
    QVERIFY(f3.regs.isEmpty());

    const FrameRecord& f4 = recs.at(3);
    QVERIFY(f4.result == FrameResult::Ok);
    QVERIFY(f4.suspicious);

    const FrameRecord& f5 = recs.at(4);
    QVERIFY(f5.result == FrameResult::Ok);
    QVERIFY(!f5.suspicious);

    const Snapshot snap = engine.snapshot();
    QCOMPARE(snap.seg[0].exception, quint64(1));
    QCOMPARE(snap.seg[0].crc, quint64(1));
    QVERIFY(snap.seg[0].ok >= 3);
    QCOMPARE(snap.seg[0].lastExceptionCode, quint64(0x02));
    QCOMPARE(snap.seg[0].response.n, snap.seg[0].ok);
}

void TestEngine::frameErrors()
{
    PollConfig cfg = twoSegConfig(40, 20);
    cfg.seg[1].enabled = false;
    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    fake->sequence = {
        FakeTransport::badAddrBehavior(1),
        FakeTransport::badFcBehavior(1),
        FakeTransport::badByteCountBehavior(1),
        FakeTransport::okBehavior(2, 0x6000),
    };
    fake->defaultBehavior = FakeTransport::okBehavior(2);
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));
    engine.start(cfg);
    for (int i = 0; i < 400 && fake->writes.size() < 4; ++i)
        QTest::qWait(10);
    engine.requestStop();
    QVERIFY(engine.wait(3000));

    const QVector<FrameRecord> recs = engine.takeRecords();
    QVERIFY(recs.size() >= 4);
    QVERIFY2(recs.at(0).result == FrameResult::FrameError, "地址不符应判帧错");
    QVERIFY2(recs.at(1).result == FrameResult::FrameError, "功能码不符应判帧错");
    QVERIFY2(recs.at(2).result == FrameResult::FrameError, "byteCount 不符应判帧错");
    QVERIFY(recs.at(3).result == FrameResult::Ok);
    QVERIFY(recs.at(3).suspicious);
    QVERIFY(fake->purgeCount >= 3);
    const Snapshot snap = engine.snapshot();
    QCOMPARE(snap.seg[0].frameErr, quint64(3));
    QCOMPARE(snap.seg[0].timeout, quint64(0));
    QCOMPARE(snap.seg[0].crc, quint64(0));
}

void TestEngine::stopLimitAndRestartResets()
{
    PollConfig cfg = twoSegConfig(50, 20);
    cfg.seg[1].enabled = false;

    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    fake->defaultBehavior = FakeTransport::okBehavior(2, 0x7000);
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));

    engine.start(cfg);
    QTest::qWait(400);
    QVERIFY(engine.isRunning());
    const qint64 t0 = QDateTime::currentMSecsSinceEpoch();
    engine.requestStop();
    const bool exited = engine.wait(1000);
    const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - t0;
    QVERIFY2(exited, "requestStop 后线程应在 1 s 内退出");
    QVERIFY(elapsed < 500);
    QVERIFY(!engine.isRunning());
    QVERIFY(engine.snapshot().frames > 0);

    // 再次 start：统计与记录清零
    engine.start(cfg);
    QTest::qWait(300);
    engine.requestStop();
    QVERIFY(engine.wait(3000));
    const Snapshot snap = engine.snapshot();
    QVERIFY(snap.frames > 0 && snap.frames < 40);
    QCOMPARE(snap.recordCount, quint64(snap.frames));
    QCOMPARE(fake->openCount, 2);
    const QVector<FrameRecord> recs = engine.takeRecords();
    QCOMPARE(recs.first().seq, quint64(1));
    QCOMPARE(recs.last().seq, snap.frames);
}

void TestEngine::writeErrorEmitsRunError()
{
    PollConfig cfg = twoSegConfig(20, 20);
    cfg.seg[1].enabled = false;

    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    FakeTransport::Behavior b = FakeTransport::okBehavior(2);
    b.failWrite = true;
    fake->defaultBehavior = b;
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));

    QSignalSpy errSpy(&engine, &PollEngine::runError);
    QSignalSpy stopSpy(&engine, &PollEngine::stopped);
    engine.start(cfg);
    QVERIFY(engine.wait(3000));
    QCOMPARE(errSpy.count(), 1);
    QCOMPARE(stopSpy.count(), 1);
    QCOMPARE(stopSpy.at(0).at(0).toBool(), true);
    QVERIFY(!engine.isRunning());

    const QVector<FrameRecord> recs = engine.takeRecords();
    QCOMPARE(recs.size(), 1);
    QVERIFY(recs.at(0).result == FrameResult::FrameError);
    QVERIFY(stopSpy.at(0).at(1).toString().contains(QStringLiteral("模拟写串口失败")));
}

void TestEngine::openFailureEmitsStopped()
{
    PollConfig cfg = twoSegConfig(20, 20);
    cfg.seg[1].enabled = false;

    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    fake->failOpen = true;
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));

    QSignalSpy startedSpy(&engine, &PollEngine::started);
    QSignalSpy stopSpy(&engine, &PollEngine::stopped);
    engine.start(cfg);
    QVERIFY(engine.wait(3000));
    QCOMPARE(startedSpy.count(), 0);
    QCOMPARE(stopSpy.count(), 1);
    QCOMPARE(stopSpy.at(0).at(0).toBool(), true);
    QCOMPARE(stopSpy.at(0).at(1).toString(), QStringLiteral("模拟打开串口失败"));
    QVERIFY(!engine.isRunning());
    QVERIFY(engine.takeRecords().isEmpty());
}

void TestEngine::insertFrameAfterRegularFrame()
{
    PollConfig cfg = twoSegConfig(20, 50);
    cfg.insert[0].enabled = true;
    cfg.insert[0].triggerFrame = 2;
    cfg.insert[0].request = buildReadHolding(2, 0x0100, 2);

    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    fake->defaultBehavior = FakeTransport::okBehavior(3, 0x1000);
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));

    engine.start(cfg);
    for (int i = 0; i < 500 && fake->writes.size() < 8; ++i)
        QTest::qWait(10);
    engine.requestStop();
    QVERIFY(engine.wait(3000));

    const QVector<FrameRecord> recs = engine.takeRecords();
    const Snapshot snap = engine.snapshot();
    QVERIFY2(recs.size() >= 8, qPrintable(QStringLiteral("recs=%1").arg(recs.size())));

    // 前两帧常规（段1、段2），第 3 条记录为插入#1，之后回到常规段1
    QVERIFY(recs.at(0).kind == FrameKind::Regular);
    QVERIFY(recs.at(1).kind == FrameKind::Regular);
    QVERIFY(recs.at(2).kind == FrameKind::Insert);
    QCOMPARE(recs.at(2).insertIndex, quint8(0));
    QCOMPARE(recs.at(2).triggerFrame, quint64(2));
    QCOMPARE(recs.at(2).round, quint64(1));
    QVERIFY2(recs.at(2).result == FrameResult::Ok, qPrintable(QStringLiteral("result=%1").arg(int(recs.at(2).result))));
    QCOMPARE(recs.at(2).requestRaw, cfg.insert[0].request);
    QCOMPARE(recs.at(2).responseRaw.size(), 9); // 5 + 2*2 寄存器
    QCOMPARE(recs.at(2).slaveAddr, quint8(2));

    QVERIFY(recs.at(3).kind == FrameKind::Regular);
    QCOMPARE(recs.at(3).segIndex, quint8(0));
    QCOMPARE(recs.at(3).startReg, quint16(0x0000));
    for (int i = 0; i < recs.size(); ++i)
        QCOMPARE(recs.at(i).seq, quint64(i + 1));

    // 每条规则每次运行只触发一次
    int insertCount = 0;
    for (const FrameRecord& r : recs) {
        if (r.kind == FrameKind::Insert) {
            ++insertCount;
            QCOMPARE(r.insertIndex, quint8(0));
            QCOMPARE(r.triggerFrame, quint64(2));
        }
    }
    QCOMPARE(insertCount, 1);

    // 插入占一个节拍槽，且前后满足 T3.5（≈1.75ms）
    const qint64 t35Ns = qint64(std::llround(t35MsForBaud(115200) * 1000000.0));
    QVERIFY(recs.at(2).t0Ns - recs.at(1).t3Ns >= t35Ns - 1000);
    QVERIFY(recs.at(3).t0Ns - recs.at(2).t3Ns >= t35Ns - 1000);
    const double insGapFromPrevT0 = nsToMs(recs.at(2).t0Ns - recs.at(1).t0Ns);
    QVERIFY2(insGapFromPrevT0 >= 19.5 && insGapFromPrevT0 < 35.0,
             qPrintable(QString::asprintf("insGap=%.3f", insGapFromPrevT0)));
    const double nextGapFromInsT0 = nsToMs(recs.at(3).t0Ns - recs.at(2).t0Ns);
    QVERIFY2(nextGapFromInsT0 >= 19.5 && nextGapFromInsT0 < 35.0,
             qPrintable(QString::asprintf("nextGap=%.3f", nextGapFromInsT0)));

    // 插入后的第一条常规帧跳过节拍间隔（避免插入扰动统计）；之后恢复正常 ≈20ms
    QCOMPARE(recs.at(3).frameIntervalMs, -1.0);
    QVERIFY2(recs.at(4).frameIntervalMs >= 19.5 && recs.at(4).frameIntervalMs < 35.0,
             qPrintable(QString::asprintf("interval=%.3f", recs.at(4).frameIntervalMs)));

    // 统计分离：插入不计入段/合计/常规节拍
    const quint64 regularFrames = quint64(recs.size() - insertCount);
    QCOMPARE(snap.frames, quint64(recs.size()));
    QCOMPARE(snap.cadence.frames, regularFrames);
    QCOMPARE(snap.seg[0].ok + snap.seg[1].ok, regularFrames);
    QCOMPARE(snap.inserted.ok, quint64(1));
    QCOMPARE(snap.inserted.timeout, quint64(0));
    QCOMPARE(snap.inserted.response.n, quint64(1));
    QCOMPARE(snap.inserted.lastInsertIndex, quint8(0));
    QCOMPARE(snap.inserted.lastTriggerFrame, quint64(2));
    QCOMPARE(snap.inserted.lastRequestRaw, cfg.insert[0].request);
    QCOMPARE(snap.inserted.lastResponseRaw, recs.at(2).responseRaw);
    // 间隔样本 = 常规帧数 - 1（首帧无间隔） - 1（插入后跳过的那一个）
    QCOMPARE(snap.cadence.interval.n, regularFrames - 2);
    QVERIFY2(snap.cadence.interval.max < 35.0,
             qPrintable(QString::asprintf("interval.max=%.3f", snap.cadence.interval.max)));
}

void TestEngine::insertOrderOneShotAndReset()
{
    PollConfig cfg = twoSegConfig(20, 50);
    cfg.insert[0].enabled = true;
    cfg.insert[0].triggerFrame = 1;
    cfg.insert[0].request = buildReadHolding(2, 0x0100, 1);
    cfg.insert[1].enabled = true;
    cfg.insert[1].triggerFrame = 1;
    cfg.insert[1].request = buildReadHolding(3, 0x0200, 2);
    cfg.insert[2].enabled = true;
    cfg.insert[2].triggerFrame = 3;
    cfg.insert[2].request = buildReadHolding(4, 0x0300, 1);

    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    fake->defaultBehavior = FakeTransport::okBehavior(2, 0x2000);
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));

    engine.start(cfg);
    for (int i = 0; i < 500 && fake->writes.size() < 10; ++i)
        QTest::qWait(10);
    engine.requestStop();
    QVERIFY(engine.wait(3000));

    const QVector<FrameRecord> recs = engine.takeRecords();
    QVERIFY(recs.size() >= 8);
    // 同帧号按规则顺序插入：R1 → 插入#1 → 插入#2 → R2 → R3 → 插入#3 → R4…
    QVERIFY(recs.at(0).kind == FrameKind::Regular);
    QVERIFY(recs.at(1).kind == FrameKind::Insert);
    QCOMPARE(recs.at(1).insertIndex, quint8(0));
    QCOMPARE(recs.at(1).triggerFrame, quint64(1));
    QVERIFY(recs.at(2).kind == FrameKind::Insert);
    QCOMPARE(recs.at(2).insertIndex, quint8(1));
    QCOMPARE(recs.at(2).triggerFrame, quint64(1));
    QVERIFY(recs.at(3).kind == FrameKind::Regular);
    QVERIFY(recs.at(4).kind == FrameKind::Regular);
    QVERIFY(recs.at(5).kind == FrameKind::Insert);
    QCOMPARE(recs.at(5).insertIndex, quint8(2));
    QCOMPARE(recs.at(5).triggerFrame, quint64(3));
    QVERIFY(recs.at(6).kind == FrameKind::Regular);

    int byRule[kMaxInsertRules] = {0, 0, 0, 0};
    for (const FrameRecord& r : recs) {
        if (r.kind == FrameKind::Insert)
            ++byRule[r.insertIndex];
    }
    QCOMPARE(byRule[0], 1);
    QCOMPARE(byRule[1], 1);
    QCOMPARE(byRule[2], 1);
    QCOMPARE(byRule[3], 0);
    QCOMPARE(engine.snapshot().inserted.ok, quint64(3));

    // 再次开始轮询：触发状态重置，三条规则再次各触发一次
    const int writesBefore = fake->writes.size();
    engine.start(cfg);
    for (int i = 0; i < 600 && fake->writes.size() < writesBefore + 12; ++i)
        QTest::qWait(10);
    engine.requestStop();
    QVERIFY(engine.wait(3000));
    const Snapshot snap2 = engine.snapshot();
    QCOMPARE(snap2.inserted.ok, quint64(3));
    const QVector<FrameRecord> recs2 = engine.takeRecords();
    int byRule2[kMaxInsertRules] = {0, 0, 0, 0};
    for (const FrameRecord& r : recs2) {
        if (r.kind == FrameKind::Insert)
            ++byRule2[r.insertIndex];
    }
    QCOMPARE(byRule2[0], 1);
    QCOMPARE(byRule2[1], 1);
    QCOMPARE(byRule2[2], 1);
    QCOMPARE(byRule2[3], 0);
}

void TestEngine::insertFailureKeepsRegularStatsClean()
{
    PollConfig cfg = twoSegConfig(20, 20);
    cfg.seg[0].enabled = true;
    cfg.seg[1].enabled = false;
    cfg.insert[0].enabled = true;
    cfg.insert[0].triggerFrame = 2;
    cfg.insert[0].request = buildReadHolding(2, 0x0300, 2);

    PollEngine engine;
    FakeTransport* fake = new FakeTransport();
    fake->defaultBehavior = FakeTransport::okBehavior(2, 0x5000);
    fake->setBehavior(2, 0x0300, FakeTransport::noResponseBehavior());
    engine.setTransport(std::unique_ptr<SerialTransport>(fake));

    engine.start(cfg);
    for (int i = 0; i < 500 && fake->writes.size() < 6; ++i)
        QTest::qWait(10);
    engine.requestStop();
    QVERIFY(engine.wait(3000));

    const QVector<FrameRecord> recs = engine.takeRecords();
    const Snapshot snap = engine.snapshot();
    QVERIFY(recs.size() >= 6);
    QVERIFY(recs.at(0).kind == FrameKind::Regular);
    QVERIFY(recs.at(1).kind == FrameKind::Regular);
    QVERIFY(recs.at(2).kind == FrameKind::Insert);
    QVERIFY(recs.at(2).result == FrameResult::Timeout);
    QVERIFY(recs.at(2).requestRaw == cfg.insert[0].request);
    QVERIFY(recs.at(2).responseRaw.isEmpty());
    QVERIFY(recs.at(3).kind == FrameKind::Regular);
    QVERIFY(recs.at(3).result == FrameResult::Ok);
    QVERIFY2(recs.at(3).suspicious, "插入包超时后的紧接成功常规帧应标可疑");
    QCOMPARE(recs.at(3).frameIntervalMs, -1.0);
    QVERIFY(recs.at(4).frameIntervalMs >= 19.5 && recs.at(4).frameIntervalMs < 35.0);

    // 插入超时单列统计，不污染段1/合计
    QCOMPARE(snap.inserted.timeout, quint64(1));
    QCOMPARE(snap.inserted.ok, quint64(0));
    QCOMPARE(snap.seg[0].timeout, quint64(0));
    QCOMPARE(snap.total.timeout, quint64(0));
    QCOMPARE(snap.inserted.lastResult, FrameResult::Timeout);
    QCOMPARE(snap.inserted.lastInsertIndex, quint8(0));
    QCOMPARE(snap.inserted.lastTriggerFrame, quint64(2));
    // 常规帧统计只含常规帧
    int regularCount = 0;
    for (const FrameRecord& r : recs) {
        if (r.kind == FrameKind::Regular)
            ++regularCount;
    }
    QCOMPARE(snap.cadence.frames, quint64(regularCount));
    QCOMPARE(snap.seg[0].ok, quint64(regularCount));
}

QTEST_GUILESS_MAIN(TestEngine)
#include "test_engine.moc"
