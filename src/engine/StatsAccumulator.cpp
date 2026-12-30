#include "engine/StatsAccumulator.h"

#include <algorithm>

// ---------------- MetricHistogram ----------------

MetricHistogram::MetricHistogram()
    : m_bins(static_cast<size_t>(kBinCount), 0u)
{
}

void MetricHistogram::reset()
{
    m_n = 0;
    m_sum = 0.0;
    m_min = 0.0;
    m_max = 0.0;
    m_overflow = 0;
    std::fill(m_bins.begin(), m_bins.end(), 0u);
}

void MetricHistogram::add(double ms)
{
    if (ms < 0.0)
        ms = 0.0; // 负值不应出现；归入 0 桶
    if (m_n == 0) {
        m_min = ms;
        m_max = ms;
    } else {
        if (ms < m_min)
            m_min = ms;
        if (ms > m_max)
            m_max = ms;
    }
    ++m_n;
    m_sum += ms;

    const double rawIdx = ms / kBinWidthMs;
    if (rawIdx >= double(kBinCount)) {
        ++m_overflow;
        return;
    }
    int idx = static_cast<int>(rawIdx);
    if (idx < 0)
        idx = 0;
    if (idx >= kBinCount)
        idx = kBinCount - 1;
    ++m_bins[static_cast<size_t>(idx)];
}

double MetricHistogram::percentile(double p) const
{
    if (m_n == 0)
        return 0.0;
    if (p < 0.0)
        p = 0.0;
    if (p > 1.0)
        p = 1.0;
    const double target = p * double(m_n);
    quint64 cum = 0;
    for (int i = 0; i < kBinCount; ++i) {
        const quint32 c = m_bins[static_cast<size_t>(i)];
        if (c == 0)
            continue;
        cum += c;
        if (double(cum) >= target)
            return double(i + 1) * kBinWidthMs;
    }
    // 目标落在溢出桶（或浮点边界之外）：返回精确最大值
    return m_max;
}

MetricStat MetricHistogram::toStat() const
{
    MetricStat s;
    s.n = m_n;
    if (m_n == 0)
        return s;
    s.min = m_min;
    s.avg = m_sum / double(m_n);
    s.max = m_max;
    s.p95 = percentile(0.95);
    s.p99 = percentile(0.99);
    return s;
}

// ---------------- StatsAccumulator ----------------

namespace {

MetricStat statFrom(const MetricHistogram& h)
{
    return h.toStat();
}

} // namespace

StatsAccumulator::StatsAccumulator() = default;

void StatsAccumulator::reset()
{
    for (int i = 0; i < kMaxSegments; ++i) {
        Seg& s = m_seg[i];
        s = Seg();
    }
    m_insert = Seg();
    m_insertLastIndex = 0;
    m_insertLastTrigger = 0;
    m_insertLastRequest.clear();
    m_insertLastResponse.clear();
    m_totalOk = 0;
    m_totalTimeout = 0;
    m_totalCrc = 0;
    m_totalException = 0;
    m_totalFrameErr = 0;
    m_totalSuspicious = 0;
    m_cadenceFrames = 0;
    m_overrun = 0;
    m_lastIntervalMs = -1;
    m_intervalHist.reset();
    m_durationHist.reset();
}

void StatsAccumulator::addFrame(const FrameRecord& r)
{
    if (r.kind == FrameKind::Insert) {
        Seg& s = m_insert;
        switch (r.result) {
        case FrameResult::Ok: ++s.ok; break;
        case FrameResult::Timeout: ++s.timeout; break;
        case FrameResult::CrcError: ++s.crc; break;
        case FrameResult::ExceptionCode: ++s.exception; break;
        case FrameResult::FrameError: ++s.frameErr; break;
        }
        if (r.suspicious)
            ++s.suspicious;
        s.lastResult = r.result;
        s.lastFrameWallMs = r.wallMsAtT0;
        s.lastResponseMs = r.responseMs;
        if (r.result == FrameResult::ExceptionCode)
            s.lastExceptionCode = r.exceptionCode;
        if (r.result == FrameResult::Ok) {
            s.send.add(r.sendMs);
            if (r.slaveDelayMs >= 0.0)
                s.slaveDelay.add(r.slaveDelayMs);
            s.response.add(r.responseMs);
            s.e2e.add(r.e2eMs);
            s.hasData = true;
            s.lastOkWallMs = r.wallMsAtT0;
            s.lastRegs = r.regs;
        }
        m_insertLastIndex = r.insertIndex;
        m_insertLastTrigger = r.triggerFrame;
        m_insertLastRequest = r.requestRaw;
        m_insertLastResponse = r.responseRaw;
        return;
    }

    const int idx = (r.segIndex < 2) ? int(r.segIndex) : 0;
    Seg& s = m_seg[idx];

    switch (r.result) {
    case FrameResult::Ok:
        ++s.ok;
        ++m_totalOk;
        break;
    case FrameResult::Timeout:
        ++s.timeout;
        ++m_totalTimeout;
        break;
    case FrameResult::CrcError:
        ++s.crc;
        ++m_totalCrc;
        break;
    case FrameResult::ExceptionCode:
        ++s.exception;
        ++m_totalException;
        break;
    case FrameResult::FrameError:
        ++s.frameErr;
        ++m_totalFrameErr;
        break;
    }
    if (r.suspicious) {
        ++s.suspicious;
        ++m_totalSuspicious;
    }

    s.lastResult = r.result;
    s.lastFrameWallMs = r.wallMsAtT0;
    s.lastResponseMs = r.responseMs;
    if (r.result == FrameResult::ExceptionCode)
        s.lastExceptionCode = r.exceptionCode;

    if (r.result == FrameResult::Ok) {
        s.lastStartReg = r.startReg;
        s.send.add(r.sendMs);
        if (r.slaveDelayMs >= 0.0)
            s.slaveDelay.add(r.slaveDelayMs);
        s.response.add(r.responseMs);
        s.e2e.add(r.e2eMs);
        s.hasData = true;
        s.lastOkWallMs = r.wallMsAtT0;
        s.lastRegs = r.regs;
    }
}

void StatsAccumulator::addCadence(double intervalMs, double frameDurationMs, int targetPeriodMs)
{
    ++m_cadenceFrames;
    if (frameDurationMs >= 0.0)
        m_durationHist.add(frameDurationMs);
    if (intervalMs >= 0.0) {
        m_intervalHist.add(intervalMs);
        if (intervalMs > double(targetPeriodMs) + 0.5)
            ++m_overrun;
    }
    m_lastIntervalMs = intervalMs;
}

Snapshot StatsAccumulator::snapshot() const
{
    Snapshot snap;

    for (int i = 0; i < kMaxSegments; ++i) {
        const Seg& s = m_seg[i];
        SegmentSnapshot& o = snap.seg[i];
        o.ok = s.ok;
        o.timeout = s.timeout;
        o.crc = s.crc;
        o.exception = s.exception;
        o.frameErr = s.frameErr;
        o.suspicious = s.suspicious;
        o.lastExceptionCode = s.lastExceptionCode;
        o.send = statFrom(s.send);
        o.slaveDelay = statFrom(s.slaveDelay);
        o.response = statFrom(s.response);
        o.e2e = statFrom(s.e2e);
        o.hasData = s.hasData;
        o.lastOkWallMs = s.lastOkWallMs;
        o.lastResult = s.lastResult;
        o.lastResponseMs = s.lastResponseMs;
        o.lastFrameWallMs = s.lastFrameWallMs;
        o.lastRegs = s.lastRegs;
        o.lastStartReg = s.lastStartReg;
    }

    snap.total.ok = m_totalOk;
    snap.total.timeout = m_totalTimeout;
    snap.total.crc = m_totalCrc;
    snap.total.exception = m_totalException;
    snap.total.frameErr = m_totalFrameErr;
    snap.total.suspicious = m_totalSuspicious;
    snap.total.lastExceptionCode = m_seg[0].lastExceptionCode ? m_seg[0].lastExceptionCode : m_seg[1].lastExceptionCode;
    snap.total.hasData = m_seg[0].hasData || m_seg[1].hasData;

    {
        const Seg& s = m_insert;
        InsertSnapshot& o = snap.inserted;
        o.ok = s.ok;
        o.timeout = s.timeout;
        o.crc = s.crc;
        o.exception = s.exception;
        o.frameErr = s.frameErr;
        o.suspicious = s.suspicious;
        o.lastExceptionCode = s.lastExceptionCode;
        o.send = statFrom(s.send);
        o.slaveDelay = statFrom(s.slaveDelay);
        o.response = statFrom(s.response);
        o.e2e = statFrom(s.e2e);
        o.hasData = s.hasData;
        o.lastOkWallMs = s.lastOkWallMs;
        o.lastFrameWallMs = s.lastFrameWallMs;
        o.lastResult = s.lastResult;
        o.lastResponseMs = s.lastResponseMs;
        o.lastInsertIndex = m_insertLastIndex;
        o.lastTriggerFrame = m_insertLastTrigger;
        o.lastRequestRaw = m_insertLastRequest;
        o.lastResponseRaw = m_insertLastResponse;
    }

    snap.frames = m_totalOk + m_totalTimeout + m_totalCrc + m_totalException + m_totalFrameErr;

    snap.cadence.frames = m_cadenceFrames;
    snap.cadence.overrun = m_overrun;
    snap.cadence.interval = statFrom(m_intervalHist);
    snap.cadence.duration = statFrom(m_durationHist);
    snap.cadence.lastIntervalMs = m_lastIntervalMs;

    return snap;
}
