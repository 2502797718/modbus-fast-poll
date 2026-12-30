#pragma once

#include "PollTypes.h"

#include <vector>

// 0.1 ms 分桶直方图：覆盖 [0, 2000) ms，超出部分进溢出桶；P95/P99 为分桶近似（误差 ≤ 0.1 ms）
class MetricHistogram {
public:
    static constexpr double kBinWidthMs = 0.1;
    static constexpr int kBinCount = 20000; // 20000 * 0.1 = 2000 ms

    MetricHistogram();

    void reset();
    void add(double ms);

    quint64 count() const { return m_n; }
    double minMs() const { return m_n ? m_min : 0.0; }
    double maxMs() const { return m_n ? m_max : 0.0; }
    double avgMs() const { return m_n ? m_sum / double(m_n) : 0.0; }

    // 累计计数首次 ≥ p*n 的桶，返回该桶上界；落入溢出桶时返回 max
    double percentile(double p) const;

    MetricStat toStat() const;

private:
    quint64 m_n = 0;
    double m_sum = 0.0;
    double m_min = 0.0;
    double m_max = 0.0;
    std::vector<quint32> m_bins;
    quint64 m_overflow = 0;
};

// 累计统计：每段计数 + 4 个耗时直方图；单帧节拍 2 个直方图；合计行 = 段1 + 段2 计数
class StatsAccumulator {
public:
    StatsAccumulator();

    void reset();
    void addFrame(const FrameRecord& r);
    // 单帧节拍：intervalMs=与上一帧 t0 间隔（首帧 -1），frameDurationMs=该帧 t3-t0
    void addCadence(double intervalMs, double frameDurationMs, int targetPeriodMs);
    Snapshot snapshot() const;

private:
    struct Seg {
        quint64 ok = 0;
        quint64 timeout = 0;
        quint64 crc = 0;
        quint64 exception = 0;
        quint64 frameErr = 0;
        quint64 suspicious = 0;
        quint64 lastExceptionCode = 0;
        MetricHistogram send;
        MetricHistogram slaveDelay;
        MetricHistogram response;
        MetricHistogram e2e;
        bool hasData = false;
        qint64 lastOkWallMs = 0;
        qint64 lastFrameWallMs = -1;
        FrameResult lastResult = FrameResult::Timeout;
        double lastResponseMs = -1;
        QVector<quint16> lastRegs;
        quint16 lastStartReg = 0;
    };

    Seg m_seg[kMaxSegments];
    Seg m_insert;
    quint8 m_insertLastIndex = 0;
    quint64 m_insertLastTrigger = 0;
    QByteArray m_insertLastRequest;
    QByteArray m_insertLastResponse;
    quint64 m_totalOk = 0;
    quint64 m_totalTimeout = 0;
    quint64 m_totalCrc = 0;
    quint64 m_totalException = 0;
    quint64 m_totalFrameErr = 0;
    quint64 m_totalSuspicious = 0;

    quint64 m_cadenceFrames = 0;
    quint64 m_overrun = 0;
    double m_lastIntervalMs = -1;
    MetricHistogram m_intervalHist;
    MetricHistogram m_durationHist;
};
