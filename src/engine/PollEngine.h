#pragma once

#include "PollTypes.h"
#include "engine/StatsAccumulator.h"

#include <QThread>

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>

class SerialTransport;

// 采集线程：独占串口，按「停等 + 轮周期节拍」调度，记录四时标并累计统计
class PollEngine : public QThread {
    Q_OBJECT
public:
    explicit PollEngine(QObject* parent = nullptr);
    ~PollEngine() override;

    // 测试注入（不调用则使用 WinSerialTransport）；引擎接管所有权，close 后保留到引擎析构
    void setTransport(std::unique_ptr<SerialTransport> transport);
    // 仅在测试中调整环形缓冲容量（默认 kMaxRecords）
    void setRecordCapacity(int capacity);

    // 重置统计与记录后启动采集线程（需先停止）
    void start(const PollConfig& cfg);
    void requestStop();
    bool isRunning() const;

    // 清空统计与记录（停止状态下使用）
    void clearStats();

    Snapshot snapshot() const;
    QVector<FrameRecord> takeRecords() const;

signals:
    void started();
    void stopped(bool portError, const QString& err);
    void runError(const QString& err);

protected:
    void run() override;

private:
    void appendRecord(const FrameRecord& rec, int targetPeriodMs);

    std::unique_ptr<SerialTransport> m_transport;

    mutable std::mutex m_mutex;
    std::deque<FrameRecord> m_records;
    StatsAccumulator m_stats;
    PollConfig m_config;
    quint64 m_framesTotal = 0;
    qint64 m_runStartWallMs = 0;
    qint64 m_runStartNs = 0;
    qint64 m_runEndNs = 0;
    qint64 m_firstT0Ns = 0;
    int m_recordCapacity = kMaxRecords;

    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_running{false};
};
