#pragma once

#include "PollTypes.h"

#include <QMainWindow>
#include <QVector>

#include <thread>

class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTabWidget;
class QTableWidget;
class QTimer;
class PollEngine;

// 唯一主窗口：配置串口与采集段、显示实时数据与统计、异步导出 CSV
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    // 从界面收集并校验配置；失败返回 false 并写 err / badWidget（不弹窗）
    bool collectConfig(PollConfig* cfg, QString* err, QWidget** badWidget = nullptr) const;

    // 按给定路径异步导出帧明细 + 汇总（后台线程写盘）
    void exportTo(const QString& detailPath);

signals:
    void exportFinished(bool ok, const QString& detailPath, const QString& summaryPath, const QString& error);

private slots:
    void onRefreshPorts();
    void onStartClicked();
    void onStopClicked();
    void onClearClicked();
    void onExportClicked();
    void onRefreshTimer();
    void onEngineStarted();
    void onEngineStopped(bool portError, const QString& err);
    void onEngineRunError(const QString& err);
    void onApplyFtdiLatency();

private:
    void buildUi();
    QWidget* buildSerialGroup();
    QWidget* buildParamGroup();
    QWidget* buildSegmentGroup();
    QWidget* buildInsertGroup();
    QWidget* buildDataGroup();
    QWidget* buildStatsGroup();

    void refreshLowerBound();
    void applyPollingState(bool polling);
    void refreshFromSnapshot(bool force);
    void resetDataViews();
    void updateSegmentView(int seg, const SegmentSnapshot& s);
    void updateExportButton();
    void notifyInfo(const QString& title, const QString& text);
    void notifyWarning(const QString& title, const QString& text);
    void updateFtdiLatencyUi();
    bool validateInsertRow(int idx) const;
    qint64 parseStartReg(const QString& text) const;

    PollEngine* m_engine = nullptr;
    QTimer* m_refreshTimer = nullptr;

    bool m_polling = false;
    bool m_exporting = false;
    quint64 m_lastFrames = 0;
    quint64 m_lastRounds = 0;
    quint64 m_lastRecordCount = 0;
    QString m_pendingRunError;
    std::thread m_exportThread;

    // 串口
    QGroupBox* m_serialGroup = nullptr;
    QComboBox* m_portCombo = nullptr;
    QPushButton* m_refreshPortsBtn = nullptr;
    QComboBox* m_baudCombo = nullptr;
    QComboBox* m_parityCombo = nullptr;
    QComboBox* m_stopBitsCombo = nullptr;
    QSpinBox* m_ftdiLatencySpin = nullptr;
    QPushButton* m_ftdiApplyBtn = nullptr;
    QLabel* m_ftdiStateLabel = nullptr;
    bool m_ftdiSupported = false;

    // 轮询参数
    QGroupBox* m_paramGroup = nullptr;
    QSpinBox* m_targetPeriodSpin = nullptr;
    QSpinBox* m_timeoutSpin = nullptr;
    QLabel* m_lowerBoundLabel = nullptr;

    // 采集段
    QGroupBox* m_segGroup = nullptr;
    QCheckBox* m_segEnabled[kMaxSegments] = {nullptr, nullptr};
    QSpinBox* m_segAddr[kMaxSegments] = {nullptr, nullptr};
    QLineEdit* m_segStart[kMaxSegments] = {nullptr, nullptr};
    QSpinBox* m_segCount[kMaxSegments] = {nullptr, nullptr};

    // 插入数据包（最多 4 条规则）
    QGroupBox* m_insertGroup = nullptr;
    QCheckBox* m_insertEnabled[kMaxInsertRules] = {};
    QSpinBox* m_insertTrigger[kMaxInsertRules] = {};
    QLineEdit* m_insertHex[kMaxInsertRules] = {};
    QPushButton* m_insertCrcBtn[kMaxInsertRules] = {};
    QPushButton* m_insertCheckBtn[kMaxInsertRules] = {};
    QLabel* m_insertState[kMaxInsertRules] = {};
    QLabel* m_insertLastLabel = nullptr;

    // 按钮与状态
    QPushButton* m_startBtn = nullptr;
    QPushButton* m_stopBtn = nullptr;
    QPushButton* m_clearBtn = nullptr;
    QPushButton* m_exportBtn = nullptr;
    QLabel* m_statusLabel = nullptr;

    // 实时数据
    QTabWidget* m_dataTabs = nullptr;
    QLabel* m_resultLabel[kMaxSegments] = {nullptr, nullptr};
    QTableWidget* m_regTable[kMaxSegments] = {nullptr, nullptr};

    // 统计
    QTableWidget* m_countTable = nullptr;
    QTableWidget* m_statTable = nullptr;
    QLabel* m_roundLabel = nullptr;

    // 已展示的最近一次成功数据（避免无谓重建表格）
    bool m_shownValid[kMaxSegments] = {false, false};
    QVector<quint16> m_shownRegs[kMaxSegments];
    quint16 m_shownStart[kMaxSegments] = {0, 0};
};
