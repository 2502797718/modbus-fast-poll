#include "ui/MainWindow.h"

#include "engine/PollEngine.h"
#include "export/CsvExporter.h"
#include "io/FtdiLatency.h"
#include "protocol/ModbusRtu.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMetaObject>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QScreen>
#include <QScrollArea>
#include <QSerialPortInfo>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

namespace {

void setCell(QTableWidget* table, int row, int col, const QString& text)
{
    QTableWidgetItem* it = table->item(row, col);
    if (!it) {
        it = new QTableWidgetItem(text);
        it->setFlags(Qt::ItemIsEnabled);
        it->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        table->setItem(row, col, it);
    } else if (it->text() != text) {
        it->setText(text);
    }
}

QString resultText(FrameResult r)
{
    switch (r) {
    case FrameResult::Ok: return QStringLiteral("成功");
    case FrameResult::Timeout: return QStringLiteral("超时");
    case FrameResult::CrcError: return QStringLiteral("CRC错");
    case FrameResult::ExceptionCode: return QStringLiteral("异常码");
    case FrameResult::FrameError: return QStringLiteral("帧错");
    }
    return QString();
}

QTableWidget* makeReadOnlyTable(int rows, int cols, const QStringList& headers, QWidget* parent)
{
    auto* t = new QTableWidget(rows, cols, parent);
    t->setHorizontalHeaderLabels(headers);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionMode(QAbstractItemView::NoSelection);
    t->setFocusPolicy(Qt::NoFocus);
    t->verticalHeader()->setVisible(false);
    t->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    return t;
}

} // namespace

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("Modbus 高速抄表"));
    // 默认尺寸不超过当前屏幕可用区域，小屏上窗口不会被截断；用户仍可自由缩放/最大化
    QSize initialSize(1140, 960);
    if (QScreen* scr = QGuiApplication::primaryScreen()) {
        const QRect avail = scr->availableGeometry();
        initialSize.setWidth(qBound(760, avail.width() - 40, 1140));
        initialSize.setHeight(qBound(560, avail.height() - 60, 960));
    }
    resize(initialSize);

    m_engine = new PollEngine(this);
    buildUi();

    connect(m_engine, &PollEngine::started, this, &MainWindow::onEngineStarted, Qt::QueuedConnection);
    connect(m_engine, &PollEngine::stopped, this, &MainWindow::onEngineStopped, Qt::QueuedConnection);
    connect(m_engine, &PollEngine::runError, this, &MainWindow::onEngineRunError, Qt::QueuedConnection);

    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setInterval(100);
    connect(m_refreshTimer, &QTimer::timeout, this, &MainWindow::onRefreshTimer);
    m_refreshTimer->start();

    applyPollingState(false);
    resetDataViews();
    refreshLowerBound();
    refreshFromSnapshot(true);
}

MainWindow::~MainWindow()
{
    if (m_refreshTimer)
        m_refreshTimer->stop();
    if (m_engine) {
        m_engine->requestStop();
        m_engine->wait(2000);
    }
    if (m_exportThread.joinable())
        m_exportThread.join();
}

void MainWindow::buildUi()
{
    auto* central = new QWidget(this);
    auto* root = new QVBoxLayout(central);
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(0);

    // 顶部配置区：放进独立滚动区，窗口变小时可滚动而不截断，也允许通过主分隔条压缩
    auto* cfgPanel = new QWidget(central);
    auto* cfgLay = new QVBoxLayout(cfgPanel);
    cfgLay->setContentsMargins(0, 0, 0, 0);
    cfgLay->setSpacing(6);
    cfgLay->addWidget(buildSerialGroup());
    cfgLay->addWidget(buildParamGroup());
    cfgLay->addWidget(buildSegmentGroup());
    cfgLay->addWidget(buildInsertGroup());

    auto* btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 0, 0, 0);
    m_startBtn = new QPushButton(QStringLiteral("开始轮询"), cfgPanel);
    m_startBtn->setObjectName(QStringLiteral("startBtn"));
    m_stopBtn = new QPushButton(QStringLiteral("停止"), cfgPanel);
    m_stopBtn->setObjectName(QStringLiteral("stopBtn"));
    m_clearBtn = new QPushButton(QStringLiteral("清空统计"), cfgPanel);
    m_clearBtn->setObjectName(QStringLiteral("clearBtn"));
    m_exportBtn = new QPushButton(QStringLiteral("导出 CSV…"), cfgPanel);
    m_exportBtn->setObjectName(QStringLiteral("exportBtn"));
    btnRow->addWidget(m_startBtn);
    btnRow->addWidget(m_stopBtn);
    btnRow->addWidget(m_clearBtn);
    btnRow->addWidget(m_exportBtn);
    btnRow->addStretch(1);
    m_statusLabel = new QLabel(QStringLiteral("状态: 已停止"), cfgPanel);
    m_statusLabel->setObjectName(QStringLiteral("statusLabel"));
    btnRow->addWidget(m_statusLabel);
    cfgLay->addLayout(btnRow);

    auto* cfgScroll = new QScrollArea(central);
    cfgScroll->setObjectName(QStringLiteral("configScroll"));
    cfgScroll->setWidgetResizable(true);
    cfgScroll->setFrameShape(QFrame::NoFrame);
    cfgScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    cfgScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    cfgScroll->setWidget(cfgPanel);

    // 下半区：实时数据与统计区之间可拖拽调整高度
    auto* resultSplitter = new QSplitter(Qt::Vertical, central);
    resultSplitter->setObjectName(QStringLiteral("mainSplitter"));
    resultSplitter->setChildrenCollapsible(false);
    resultSplitter->setHandleWidth(6);
    resultSplitter->addWidget(buildDataGroup());
    resultSplitter->addWidget(buildStatsGroup());
    resultSplitter->setStretchFactor(0, 1);
    resultSplitter->setStretchFactor(1, 1);
    resultSplitter->setSizes({220, 320});

    // 主分隔条：配置区与结果区之间可拖拽调整占比
    auto* rootSplitter = new QSplitter(Qt::Vertical, central);
    rootSplitter->setObjectName(QStringLiteral("rootSplitter"));
    rootSplitter->setChildrenCollapsible(false);
    rootSplitter->setHandleWidth(6);
    rootSplitter->addWidget(cfgScroll);
    rootSplitter->addWidget(resultSplitter);
    rootSplitter->setStretchFactor(0, 0);
    rootSplitter->setStretchFactor(1, 1);
    rootSplitter->setSizes({360, 340});
    root->addWidget(rootSplitter, 1);
    setCentralWidget(central);

    connect(m_startBtn, &QPushButton::clicked, this, &MainWindow::onStartClicked);
    connect(m_stopBtn, &QPushButton::clicked, this, &MainWindow::onStopClicked);
    connect(m_clearBtn, &QPushButton::clicked, this, &MainWindow::onClearClicked);
    connect(m_exportBtn, &QPushButton::clicked, this, &MainWindow::onExportClicked);
}

QWidget* MainWindow::buildSerialGroup()
{
    auto* g = new QGroupBox(QStringLiteral("串口"), this);
    m_serialGroup = g;
    auto* outer = new QVBoxLayout(g);
    auto* row = new QHBoxLayout();

    row->addWidget(new QLabel(QStringLiteral("串口"), g));
    m_portCombo = new QComboBox(g);
    m_portCombo->setObjectName(QStringLiteral("portCombo"));
    m_portCombo->setMinimumWidth(200);
    row->addWidget(m_portCombo);
    m_refreshPortsBtn = new QPushButton(QStringLiteral("刷新"), g);
    m_refreshPortsBtn->setObjectName(QStringLiteral("refreshPortsBtn"));
    row->addWidget(m_refreshPortsBtn);
    row->addSpacing(16);

    row->addWidget(new QLabel(QStringLiteral("波特率"), g));
    m_baudCombo = new QComboBox(g);
    m_baudCombo->setObjectName(QStringLiteral("baudCombo"));
    m_baudCombo->setEditable(true);
    m_baudCombo->addItems({QStringLiteral("9600"), QStringLiteral("19200"), QStringLiteral("38400"),
                           QStringLiteral("57600"), QStringLiteral("115200"), QStringLiteral("230400"),
                           QStringLiteral("460800"), QStringLiteral("921600")});
    m_baudCombo->setCurrentText(QStringLiteral("115200"));
    row->addWidget(m_baudCombo);
    row->addSpacing(16);

    row->addWidget(new QLabel(QStringLiteral("校验"), g));
    m_parityCombo = new QComboBox(g);
    m_parityCombo->setObjectName(QStringLiteral("parityCombo"));
    m_parityCombo->addItems({QStringLiteral("无"), QStringLiteral("奇"), QStringLiteral("偶")});
    row->addWidget(m_parityCombo);
    row->addSpacing(16);

    row->addWidget(new QLabel(QStringLiteral("停止位"), g));
    m_stopBitsCombo = new QComboBox(g);
    m_stopBitsCombo->setObjectName(QStringLiteral("stopBitsCombo"));
    m_stopBitsCombo->addItems({QStringLiteral("1"), QStringLiteral("2")});
    row->addWidget(m_stopBitsCombo);
    row->addStretch(1);
    outer->addLayout(row);

    // FTDI 驱动延迟（LatencyTimer）：只对 FTDI USB 转串口有效
    auto* ftdiRow = new QHBoxLayout();
    ftdiRow->addWidget(new QLabel(QStringLiteral("FTDI 延迟"), g));
    m_ftdiLatencySpin = new QSpinBox(g);
    m_ftdiLatencySpin->setObjectName(QStringLiteral("ftdiLatencySpin"));
    m_ftdiLatencySpin->setRange(1, 255);
    m_ftdiLatencySpin->setValue(16);
    m_ftdiLatencySpin->setSuffix(QStringLiteral(" ms"));
    m_ftdiLatencySpin->setToolTip(QStringLiteral(
        "FTDI USB 转串口驱动的 LatencyTimer：芯片收到小帧时攒批上报前的等待时间。\n"
        "驱动默认 16 ms 会把应答到达时间量化到 16 ms 节拍；调为 1 ms 可明显降低轮询延时。\n"
        "仅 FTDI 适配器支持；应用需要管理员授权（UAC），并会重启该串口设备（端口短暂消失）。"));
    ftdiRow->addWidget(m_ftdiLatencySpin);
    m_ftdiApplyBtn = new QPushButton(QStringLiteral("应用"), g);
    m_ftdiApplyBtn->setObjectName(QStringLiteral("ftdiApplyBtn"));
    ftdiRow->addWidget(m_ftdiApplyBtn);
    m_ftdiStateLabel = new QLabel(QStringLiteral("—"), g);
    m_ftdiStateLabel->setObjectName(QStringLiteral("ftdiStateLabel"));
    ftdiRow->addWidget(m_ftdiStateLabel);
    ftdiRow->addStretch(1);
    outer->addLayout(ftdiRow);

    connect(m_refreshPortsBtn, &QPushButton::clicked, this, &MainWindow::onRefreshPorts);
    connect(m_baudCombo, &QComboBox::currentTextChanged, this, [this]() { refreshLowerBound(); });
    connect(m_portCombo, &QComboBox::currentIndexChanged, this, [this](int) { updateFtdiLatencyUi(); });
    connect(m_ftdiApplyBtn, &QPushButton::clicked, this, &MainWindow::onApplyFtdiLatency);

    onRefreshPorts();
    return g;
}

QWidget* MainWindow::buildParamGroup()
{
    auto* g = new QGroupBox(QStringLiteral("轮询参数"), this);
    m_paramGroup = g;
    auto* lay = new QVBoxLayout(g);
    auto* row = new QHBoxLayout();

    row->addWidget(new QLabel(QStringLiteral("目标周期(单帧)"), g));
    m_targetPeriodSpin = new QSpinBox(g);
    m_targetPeriodSpin->setObjectName(QStringLiteral("targetPeriodSpin"));
    m_targetPeriodSpin->setRange(1, 60000);
    m_targetPeriodSpin->setValue(20);
    m_targetPeriodSpin->setSuffix(QStringLiteral(" ms"));
    m_targetPeriodSpin->setToolTip(QStringLiteral("相邻两次单帧读写请求起始时刻（t0）的目标间隔，与启用段数无关"));
    row->addWidget(m_targetPeriodSpin);
    row->addWidget(new QLabel(QStringLiteral("(1~60000)"), g));
    row->addSpacing(16);

    row->addWidget(new QLabel(QStringLiteral("响应超时(单帧)"), g));
    m_timeoutSpin = new QSpinBox(g);
    m_timeoutSpin->setObjectName(QStringLiteral("timeoutSpin"));
    m_timeoutSpin->setRange(1, 5000);
    m_timeoutSpin->setValue(100);
    m_timeoutSpin->setSuffix(QStringLiteral(" ms"));
    m_timeoutSpin->setToolTip(QStringLiteral("单帧超时：从该帧发送完成 t1 起算，不重试，与启用段数无关"));
    row->addWidget(m_timeoutSpin);
    row->addWidget(new QLabel(QStringLiteral("(1~5000)"), g));
    row->addStretch(1);
    lay->addLayout(row);

    m_lowerBoundLabel = new QLabel(g);
    m_lowerBoundLabel->setObjectName(QStringLiteral("lowerBoundLabel"));
    m_lowerBoundLabel->setToolTip(QStringLiteral(
        "单帧线速下界 = (13 + 2N) × 10 / 波特率 × 1000 + T3.5 ms（取所有启用段的最大值）\n"
        "  · 13 = 8 字节请求 + 5 字节响应开销；N = 该段寄存器数量\n"
        "  · T3.5：波特率 > 19200 时 1.75 ms，否则 3.5×10/波特率 s\n"
        "  · 仅含线上传输时间，不含从站指令周转与 USB 串口驱动延迟\n"
        "  · 目标周期按相邻两帧 t0 间隔计，与启用段数无关"));
    lay->addWidget(m_lowerBoundLabel);

    connect(m_targetPeriodSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { refreshLowerBound(); });
    connect(m_timeoutSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { refreshLowerBound(); });
    return g;
}

QWidget* MainWindow::buildSegmentGroup()
{
    auto* g = new QGroupBox(QStringLiteral("采集段"), this);
    m_segGroup = g;
    auto* grid = new QGridLayout(g);
    const PollConfig def = defaultPollConfig();

    for (int i = 0; i < kMaxSegments; ++i) {
        m_segEnabled[i] = new QCheckBox(QStringLiteral("段%1").arg(i + 1), g);
        m_segEnabled[i]->setObjectName(QStringLiteral("seg%1Enabled").arg(i + 1));
        m_segEnabled[i]->setChecked(def.seg[i].enabled);

        m_segAddr[i] = new QSpinBox(g);
        m_segAddr[i]->setObjectName(QStringLiteral("seg%1Addr").arg(i + 1));
        m_segAddr[i]->setRange(1, 247);
        m_segAddr[i]->setValue(def.seg[i].slaveAddr);

        m_segStart[i] = new QLineEdit(g);
        m_segStart[i]->setObjectName(QStringLiteral("seg%1Start").arg(i + 1));
        m_segStart[i]->setValidator(new QRegularExpressionValidator(
            QRegularExpression(QStringLiteral("^(0[xX][0-9A-Fa-f]{1,4}|[0-9]{1,5})$")), m_segStart[i]));
        m_segStart[i]->setText(QStringLiteral("0x%1").arg(def.seg[i].startReg, 4, 16, QLatin1Char('0')).toUpper().replace(QStringLiteral("0X"), QStringLiteral("0x")));
        m_segStart[i]->setMaximumWidth(120);

        m_segCount[i] = new QSpinBox(g);
        m_segCount[i]->setObjectName(QStringLiteral("seg%1Count").arg(i + 1));
        m_segCount[i]->setRange(1, kMaxRegCount);
        m_segCount[i]->setValue(def.seg[i].regCount);

        grid->addWidget(m_segEnabled[i], i, 0);
        grid->addWidget(new QLabel(QStringLiteral("从站"), g), i, 1);
        grid->addWidget(m_segAddr[i], i, 2);
        grid->addWidget(new QLabel(QStringLiteral("起始寄存器"), g), i, 3);
        grid->addWidget(m_segStart[i], i, 4);
        grid->addWidget(new QLabel(QStringLiteral("数量"), g), i, 5);
        grid->addWidget(m_segCount[i], i, 6);
        grid->setColumnStretch(7, 1);

        connect(m_segEnabled[i], &QCheckBox::toggled, this, [this](bool) { refreshLowerBound(); });
        connect(m_segCount[i], QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { refreshLowerBound(); });
    }
    return g;
}

QWidget* MainWindow::buildInsertGroup()
{
    auto* g = new QGroupBox(
        QStringLiteral("插入数据包（最多 4 包；在第 N 个常规帧后插入；每次开始轮询各触发一次）"), this);
    m_insertGroup = g;
    auto* grid = new QGridLayout(g);
    const PollConfig def = defaultPollConfig();

    for (int i = 0; i < kMaxInsertRules; ++i) {
        m_insertEnabled[i] = new QCheckBox(QStringLiteral("插入#%1").arg(i + 1), g);
        m_insertEnabled[i]->setObjectName(QStringLiteral("insert%1Enabled").arg(i + 1));
        m_insertEnabled[i]->setChecked(def.insert[i].enabled);

        m_insertTrigger[i] = new QSpinBox(g);
        m_insertTrigger[i]->setObjectName(QStringLiteral("insert%1Trigger").arg(i + 1));
        m_insertTrigger[i]->setRange(1, 100000000);
        m_insertTrigger[i]->setValue(int(def.insert[i].triggerFrame));
        m_insertTrigger[i]->setSuffix(QStringLiteral(" 包后"));
        m_insertTrigger[i]->setToolTip(QStringLiteral(
            "在第 N 个常规帧（全局跨段计数：段1=1、段2=2、段1=3…）完成并满足 T3.5 后插入一包；插入帧不占常规帧编号"));

        m_insertHex[i] = new QLineEdit(g);
        m_insertHex[i]->setObjectName(QStringLiteral("insert%1Hex").arg(i + 1));
        m_insertHex[i]->setPlaceholderText(QStringLiteral("Modbus RTU 请求报文 HEX（含 CRC），如 01 03 00 00 00 0A C5 CD"));
        m_insertHex[i]->setMinimumWidth(180);
        m_insertHex[i]->setClearButtonEnabled(true);
        m_insertHex[i]->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        if (!def.insert[i].request.isEmpty())
            m_insertHex[i]->setText(bytesToHexString(def.insert[i].request));

        m_insertCrcBtn[i] = new QPushButton(QStringLiteral("算CRC"), g);
        m_insertCrcBtn[i]->setObjectName(QStringLiteral("insert%1CrcBtn").arg(i + 1));
        m_insertCrcBtn[i]->setToolTip(QStringLiteral(
            "按当前填入的全部字节计算 Modbus CRC16，并直接在末尾追加 2 字节 CRC（不判断长度/功能码）\n"
            "若内容末尾已带旧 CRC，请先删掉末尾 2 字节再点，否则会再追加 2 字节"));

        m_insertCheckBtn[i] = new QPushButton(QStringLiteral("校验"), g);
        m_insertCheckBtn[i]->setObjectName(QStringLiteral("insert%1CheckBtn").arg(i + 1));
        m_insertCheckBtn[i]->setToolTip(QStringLiteral("校验报文格式、长度、CRC、从站地址、功能码与字段范围，并显示解析结果和期望响应长度"));

        m_insertState[i] = new QLabel(QStringLiteral("—"), g);
        m_insertState[i]->setObjectName(QStringLiteral("insert%1State").arg(i + 1));
        m_insertState[i]->setMinimumWidth(100);
        // 校验结果文字可能较长：允许被压缩截断（完整内容在 tooltip），避免撑住窗口最小宽度
        m_insertState[i]->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

        grid->addWidget(m_insertEnabled[i], i, 0);
        grid->addWidget(new QLabel(QStringLiteral("第"), g), i, 1);
        grid->addWidget(m_insertTrigger[i], i, 2);
        grid->addWidget(m_insertHex[i], i, 3);
        grid->addWidget(m_insertCrcBtn[i], i, 4);
        grid->addWidget(m_insertCheckBtn[i], i, 5);
        grid->addWidget(m_insertState[i], i, 6);

        connect(m_insertEnabled[i], &QCheckBox::toggled, this, [this, i](bool) { validateInsertRow(i); });
        connect(m_insertHex[i], &QLineEdit::textChanged, this, [this, i](const QString&) { validateInsertRow(i); });
        connect(m_insertCrcBtn[i], &QPushButton::clicked, this, [this, i]() {
            QByteArray bytes;
            QString herr;
            if (!parseHexBytes(m_insertHex[i]->text(), &bytes, &herr)) {
                validateInsertRow(i);
                if (isVisible())
                    notifyWarning(QStringLiteral("算CRC"), m_insertState[i]->toolTip());
                return;
            }
            QByteArray fixed;
            if (!appendModbusCrc(bytes, &fixed, &herr)) {
                if (m_insertState[i]) {
                    m_insertState[i]->setText(QStringLiteral("错误：") + herr);
                    m_insertState[i]->setStyleSheet(QStringLiteral("color: red;"));
                    const QString tip = QStringLiteral("CRC 补全失败\n") + herr;
                    m_insertState[i]->setToolTip(tip);
                    m_insertHex[i]->setToolTip(tip);
                }
                if (isVisible())
                    notifyWarning(QStringLiteral("算CRC"), herr);
                return;
            }
            m_insertHex[i]->setText(bytesToHexString(fixed));
            m_insertHex[i]->setCursorPosition(m_insertHex[i]->text().size());
            validateInsertRow(i);
        });
        connect(m_insertCheckBtn[i], &QPushButton::clicked, this, [this, i]() {
            const bool ok = validateInsertRow(i);
            if (!isVisible())
                return;
            if (ok)
                notifyInfo(QStringLiteral("报文校验"), m_insertState[i]->toolTip());
            else
                notifyWarning(QStringLiteral("报文校验"), m_insertState[i]->toolTip());
            if (!ok)
                m_insertHex[i]->setFocus();
        });
        validateInsertRow(i);
    }
    grid->setColumnStretch(3, 1);
    grid->setColumnStretch(6, 1);

    m_insertLastLabel = new QLabel(QStringLiteral("最近插入: —"), g);
    m_insertLastLabel->setObjectName(QStringLiteral("insertLastLabel"));
    grid->addWidget(m_insertLastLabel, kMaxInsertRules, 0, 1, 7);
    return g;
}

QWidget* MainWindow::buildDataGroup()
{
    auto* g = new QGroupBox(QStringLiteral("实时数据"), this);
    auto* lay = new QVBoxLayout(g);
    m_dataTabs = new QTabWidget(g);
    m_dataTabs->setObjectName(QStringLiteral("dataTabs"));

    for (int i = 0; i < kMaxSegments; ++i) {
        auto* page = new QWidget(m_dataTabs);
        auto* v = new QVBoxLayout(page);
        m_resultLabel[i] = new QLabel(QStringLiteral("最近结果: —"), page);
        m_resultLabel[i]->setObjectName(QStringLiteral("resultLabel%1").arg(i + 1));
        v->addWidget(m_resultLabel[i]);

        m_regTable[i] = new QTableWidget(0, 4, page);
        m_regTable[i]->setObjectName(QStringLiteral("regTable%1").arg(i + 1));
        m_regTable[i]->setHorizontalHeaderLabels({QStringLiteral("寄存器地址"), QStringLiteral("十进制"),
                                                    QStringLiteral("十六进制"), QStringLiteral("浮点值")});
        m_regTable[i]->horizontalHeaderItem(3)->setToolTip(
            QStringLiteral("每两个寄存器按 32 位 IEEE754 浮点解析（第 1 个为高 16 位，高字在前），显示在每对的第 1 行"));
        m_regTable[i]->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_regTable[i]->setSelectionBehavior(QAbstractItemView::SelectRows);
        m_regTable[i]->setSelectionMode(QAbstractItemView::SingleSelection);
        m_regTable[i]->verticalHeader()->setVisible(false);
        m_regTable[i]->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        v->addWidget(m_regTable[i]);

        m_dataTabs->addTab(page, QStringLiteral("段%1").arg(i + 1));
    }
    lay->addWidget(m_dataTabs);
    return g;
}

QWidget* MainWindow::buildStatsGroup()
{
    auto* g = new QGroupBox(QStringLiteral("统计（自本次开始累计）"), this);
    auto* lay = new QVBoxLayout(g);

    m_countTable = makeReadOnlyTable(4, 7,
        {QStringLiteral("成功"), QStringLiteral("超时"), QStringLiteral("CRC错"),
         QStringLiteral("异常码"), QStringLiteral("帧错"), QStringLiteral("可疑"),
         QStringLiteral("成功率(%)")}, g);
    m_countTable->setObjectName(QStringLiteral("countTable"));
    m_countTable->setVerticalHeaderLabels({QStringLiteral("段1"), QStringLiteral("段2"), QStringLiteral("合计"),
                                           QStringLiteral("插入")});
    m_countTable->verticalHeader()->setVisible(true);
    m_countTable->setMinimumHeight(100);
    m_countTable->setMaximumHeight(220);
    lay->addWidget(m_countTable, 1);

    m_statTable = makeReadOnlyTable(14, 7,
        {QStringLiteral("指标"), QStringLiteral("样本数"), QStringLiteral("最小"),
         QStringLiteral("平均"), QStringLiteral("最大"), QStringLiteral("P95"), QStringLiteral("P99")}, g);
    m_statTable->setObjectName(QStringLiteral("statTable"));
    const QStringList rowNames = {
        QStringLiteral("段1·发送耗时"), QStringLiteral("段1·从站响应延时"),
        QStringLiteral("段1·报文响应时长"), QStringLiteral("段1·端到端往返"),
        QStringLiteral("段2·发送耗时"), QStringLiteral("段2·从站响应延时"),
        QStringLiteral("段2·报文响应时长"), QStringLiteral("段2·端到端往返"),
        QStringLiteral("帧·实际间隔"), QStringLiteral("帧·单帧时长"),
        QStringLiteral("插入·发送耗时"), QStringLiteral("插入·从站响应延时"),
        QStringLiteral("插入·报文响应时长"), QStringLiteral("插入·端到端往返")
    };
    for (int r = 0; r < rowNames.size(); ++r) {
        auto* it = new QTableWidgetItem(rowNames.at(r));
        it->setFlags(Qt::ItemIsEnabled);
        it->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        m_statTable->setItem(r, 0, it);
        for (int c = 1; c < 7; ++c)
            setCell(m_statTable, r, c, QStringLiteral("—"));
    }
    m_statTable->setMinimumHeight(120);
    lay->addWidget(m_statTable, 1);

    m_roundLabel = new QLabel(QStringLiteral("帧次 — · 超拍 — · 最近间隔 —"), g);
    m_roundLabel->setObjectName(QStringLiteral("roundLabel"));
    lay->addWidget(m_roundLabel);

    return g;
}

void MainWindow::refreshLowerBound()
{
    if (!m_lowerBoundLabel || !m_baudCombo || !m_targetPeriodSpin)
        return;
    const int baud = m_baudCombo->currentText().trimmed().toInt();
    double bound = 0.0;
    bool any = false;
    if (baud > 0) {
        const double t35 = t35MsForBaud(baud);
        for (int i = 0; i < kMaxSegments; ++i) {
            if (!m_segEnabled[i] || !m_segEnabled[i]->isChecked())
                continue;
            any = true;
            const int n = m_segCount[i]->value();
            const double single = (13.0 + 2.0 * n) * 10.0 / double(baud) * 1000.0 + t35;
            if (single > bound)
                bound = single;
        }
    }
    if (!any || baud <= 0) {
        m_lowerBoundLabel->setStyleSheet(QString());
        m_lowerBoundLabel->setText(QStringLiteral("理论最短单帧 ≈ — ms（未启用采集段或波特率无效）"));
        return;
    }
    const int target = m_targetPeriodSpin->value();
    if (double(target) < bound) {
        m_lowerBoundLabel->setStyleSheet(QStringLiteral("color: red;"));
        m_lowerBoundLabel->setText(QStringLiteral("目标周期低于单帧线速下界，实际间隔将 ≥ 约 %1 ms").arg(bound, 0, 'f', 2));
    } else {
        m_lowerBoundLabel->setStyleSheet(QString());
        m_lowerBoundLabel->setText(QStringLiteral("理论最短单帧 ≈ %1 ms（线速下界，不含从站周转）").arg(bound, 0, 'f', 2));
    }
}

bool MainWindow::validateInsertRow(int idx) const
{
    if (idx < 0 || idx >= kMaxInsertRules || !m_insertHex[idx] || !m_insertState[idx])
        return false;
    const QString text = m_insertHex[idx]->text().trimmed();
    const bool enabled = m_insertEnabled[idx] && m_insertEnabled[idx]->isChecked();

    auto setState = [&](const QString& stateText, const QString& color, const QString& tip) {
        m_insertState[idx]->setText(stateText);
        m_insertState[idx]->setStyleSheet(color.isEmpty() ? QString() : QStringLiteral("color: %1;").arg(color));
        m_insertState[idx]->setToolTip(tip);
        m_insertHex[idx]->setToolTip(tip);
    };

    if (text.isEmpty()) {
        if (enabled) {
            setState(QStringLiteral("错误：未填写报文"), QStringLiteral("red"),
                     QStringLiteral("报文校验失败\n已启用插入规则，但未填写报文"));
            return false;
        }
        setState(QStringLiteral("—"), QStringLiteral("gray"),
                 QStringLiteral("未启用；输入报文后可点「校验」验证准确性"));
        return false;
    }

    QByteArray bytes;
    QString herr;
    if (!parseHexBytes(text, &bytes, &herr)) {
        setState(QStringLiteral("错误：") + herr, QStringLiteral("red"),
                 QStringLiteral("报文校验失败\n") + herr);
        return false;
    }
    const ModbusRequestInfo info = analyzeModbusRequest(bytes);
    if (!info.valid) {
        QString tip = QStringLiteral("报文校验失败\n") + info.error;
        if (info.error.contains(QStringLiteral("CRC")))
            tip += QStringLiteral("\n可点击「算CRC」按当前内容自动重算并补到末尾");
        setState(QStringLiteral("错误：") + info.error, QStringLiteral("red"), tip);
        return false;
    }
    const QString tip = QStringLiteral("报文校验通过（%1 字节）\n%2\n期望正常响应：%3 字节\n异常响应：5 字节")
                            .arg(bytes.size())
                            .arg(info.summary)
                            .arg(info.expectedNormalLength);
    setState(QStringLiteral("合法：") + info.summary, QStringLiteral("green"), tip);
    return true;
}

qint64 MainWindow::parseStartReg(const QString& text) const
{
    const QString t = text.trimmed();
    bool ok = false;
    qint64 v = 0;
    if (t.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive))
        v = t.mid(2).toLongLong(&ok, 16);
    else
        v = t.toLongLong(&ok, 10);
    if (!ok || v < 0 || v > 65535)
        return -1;
    return v;
}

bool MainWindow::collectConfig(PollConfig* cfg, QString* err, QWidget** badWidget) const
{
    auto fail = [&](const QString& msg, QWidget* w) {
        if (err)
            *err = msg;
        if (badWidget)
            *badWidget = w;
        return false;
    };

    PollConfig c;
    const QString port = m_portCombo->currentData().toString();
    if (port.isEmpty())
        return fail(QStringLiteral("请选择串口（未检测到串口请点「刷新」）"), m_portCombo);
    c.serial.portName = port;

    bool bok = false;
    const qint32 baud = m_baudCombo->currentText().trimmed().toInt(&bok);
    if (!bok || baud <= 0)
        return fail(QStringLiteral("波特率无效：%1").arg(m_baudCombo->currentText()), m_baudCombo);
    c.serial.baudRate = baud;

    switch (m_parityCombo->currentIndex()) {
    case 0: c.serial.parity = Parity::None; break;
    case 1: c.serial.parity = Parity::Odd; break;
    default: c.serial.parity = Parity::Even; break;
    }
    c.serial.stopBits = (m_stopBitsCombo->currentIndex() == 1) ? StopBits::Two : StopBits::One;

    c.targetPeriodMs = m_targetPeriodSpin->value();
    c.timeoutMs = m_timeoutSpin->value();
    if (c.targetPeriodMs < 1 || c.targetPeriodMs > 60000)
        return fail(QStringLiteral("目标周期超出 1~60000 ms"), m_targetPeriodSpin);
    if (c.timeoutMs < 1 || c.timeoutMs > 5000)
        return fail(QStringLiteral("响应超时超出 1~5000 ms"), m_timeoutSpin);

    int enabledCount = 0;
    for (int i = 0; i < kMaxSegments; ++i) {
        SegmentConfig& s = c.seg[i];
        s.enabled = m_segEnabled[i]->isChecked();
        s.slaveAddr = quint8(m_segAddr[i]->value());
        s.regCount = quint16(m_segCount[i]->value());
        const qint64 start = parseStartReg(m_segStart[i]->text());
        if (s.enabled) {
            ++enabledCount;
            if (start < 0)
                return fail(QStringLiteral("段%1 起始寄存器无效（0~65535，可写 0x0000 形式）").arg(i + 1), m_segStart[i]);
            if (s.slaveAddr < 1 || s.slaveAddr > 247)
                return fail(QStringLiteral("段%1 从站地址超出 1~247").arg(i + 1), m_segAddr[i]);
            if (s.regCount < 1 || s.regCount > kMaxRegCount)
                return fail(QStringLiteral("段%1 寄存器数量超出 1~%2").arg(i + 1).arg(kMaxRegCount), m_segCount[i]);
            s.startReg = quint16(start);
        } else {
            s.startReg = (start >= 0) ? quint16(start) : quint16(0);
        }
    }
    if (enabledCount == 0)
        return fail(QStringLiteral("至少启用一个采集段"), m_segEnabled[0]);

    for (int i = 0; i < kMaxInsertRules; ++i) {
        InsertRule& r = c.insert[i];
        r.enabled = m_insertEnabled[i] && m_insertEnabled[i]->isChecked();
        r.triggerFrame = m_insertTrigger[i] ? quint64(m_insertTrigger[i]->value()) : 1;
        r.request.clear();
        if (!r.enabled)
            continue;
        if (r.triggerFrame < 1)
            return fail(QStringLiteral("插入#%1 触发帧号必须 ≥ 1").arg(i + 1), m_insertTrigger[i]);
        QByteArray bytes;
        QString herr;
        if (!parseHexBytes(m_insertHex[i]->text(), &bytes, &herr))
            return fail(QStringLiteral("插入#%1 报文无效：%2").arg(i + 1).arg(herr), m_insertHex[i]);
        if (bytes.isEmpty())
            return fail(QStringLiteral("插入#%1 未填写报文").arg(i + 1), m_insertHex[i]);
        const ModbusRequestInfo info = analyzeModbusRequest(bytes);
        if (!info.valid)
            return fail(QStringLiteral("插入#%1 报文无效：%2").arg(i + 1).arg(info.error), m_insertHex[i]);
        r.request = bytes;
    }

    if (cfg)
        *cfg = c;
    if (err)
        err->clear();
    if (badWidget)
        *badWidget = nullptr;
    return true;
}

void MainWindow::applyPollingState(bool polling)
{
    m_polling = polling;
    const bool en = !polling;
    m_portCombo->setEnabled(en);
    m_refreshPortsBtn->setEnabled(en);
    m_baudCombo->setEnabled(en);
    m_parityCombo->setEnabled(en);
    m_stopBitsCombo->setEnabled(en);
    if (m_ftdiLatencySpin && m_ftdiApplyBtn) {
        if (polling) {
            m_ftdiLatencySpin->setEnabled(false);
            m_ftdiApplyBtn->setEnabled(false);
        } else {
            updateFtdiLatencyUi();
        }
    }
    m_targetPeriodSpin->setEnabled(en);
    m_timeoutSpin->setEnabled(en);
    for (int i = 0; i < kMaxSegments; ++i) {
        m_segEnabled[i]->setEnabled(en);
        m_segAddr[i]->setEnabled(en);
        m_segStart[i]->setEnabled(en);
        m_segCount[i]->setEnabled(en);
    }
    for (int i = 0; i < kMaxInsertRules; ++i) {
        if (m_insertEnabled[i]) m_insertEnabled[i]->setEnabled(en);
        if (m_insertTrigger[i]) m_insertTrigger[i]->setEnabled(en);
        if (m_insertHex[i]) m_insertHex[i]->setEnabled(en);
        if (m_insertCrcBtn[i]) m_insertCrcBtn[i]->setEnabled(en);
        if (m_insertCheckBtn[i]) m_insertCheckBtn[i]->setEnabled(en);
    }
    m_startBtn->setEnabled(!polling);
    m_stopBtn->setEnabled(polling);
    m_clearBtn->setEnabled(!polling);
    m_statusLabel->setText(polling ? QStringLiteral("状态: 轮询中") : QStringLiteral("状态: 已停止"));
    updateExportButton();
}

void MainWindow::updateExportButton()
{
    if (!m_exportBtn || !m_engine)
        return;
    const bool hasRecords = m_engine->snapshot().recordCount > 0;
    m_exportBtn->setEnabled(!m_polling && !m_exporting && hasRecords);
}

void MainWindow::resetDataViews()
{
    for (int i = 0; i < kMaxSegments; ++i) {
        if (m_resultLabel[i]) {
            m_resultLabel[i]->setText(QStringLiteral("最近结果: —"));
            m_resultLabel[i]->setStyleSheet(QString());
        }
        if (m_regTable[i]) {
            m_regTable[i]->setRowCount(0);
            m_regTable[i]->clearContents();
        }
        m_shownValid[i] = false;
        m_shownRegs[i].clear();
        m_shownStart[i] = 0;
    }
}

void MainWindow::updateSegmentView(int seg, const SegmentSnapshot& s)
{
    QLabel* label = m_resultLabel[seg];
    if (label) {
        if (s.lastFrameWallMs < 0) {
            label->setText(QStringLiteral("最近结果: —"));
            label->setStyleSheet(QString());
        } else if (s.lastResult == FrameResult::Ok) {
            const QString t = QDateTime::fromMSecsSinceEpoch(s.lastOkWallMs).toString(QStringLiteral("HH:mm:ss.zzz"));
            label->setText(QStringLiteral("最近结果: 成功 (%1) · 报文响应时长 %2 ms")
                               .arg(t, QString::number(s.lastResponseMs, 'f', 3)));
            label->setStyleSheet(QStringLiteral("color: green;"));
        } else {
            const QString t = QDateTime::fromMSecsSinceEpoch(s.lastFrameWallMs).toString(QStringLiteral("HH:mm:ss.zzz"));
            QString type = resultText(s.lastResult);
            if (s.lastResult == FrameResult::ExceptionCode)
                type = QString::asprintf("异常码 0x%02X", int(s.lastExceptionCode));
            label->setText(QStringLiteral("最近结果: %1 (%2) · 报文响应时长 %3 ms")
                               .arg(type, t, QString::number(s.lastResponseMs, 'f', 3)));
            label->setStyleSheet(QStringLiteral("color: red;"));
        }
    }

    QTableWidget* table = m_regTable[seg];
    if (!table || !s.hasData)
        return;
    const bool changed = !m_shownValid[seg] || m_shownStart[seg] != s.lastStartReg ||
                         m_shownRegs[seg] != s.lastRegs;
    if (!changed)
        return;

    const int n = s.lastRegs.size();
    const QStringList floatTexts = registerFloatTexts(s.lastRegs);
    table->setRowCount(n);
    for (int r = 0; r < n; ++r) {
        const quint16 addr = quint16(s.lastStartReg + r);
        const quint16 v = s.lastRegs.at(r);
        const QString floatText = ((r % 2) == 0 && (r / 2) < floatTexts.size())
            ? floatTexts.at(r / 2) : QString();
        const QString texts[4] = {
            QString::asprintf("0x%04X", int(addr)),
            QString::number(int(v)),
            QString::asprintf("0x%04X", int(v)),
            floatText
        };
        for (int c = 0; c < 4; ++c) {
            auto* it = new QTableWidgetItem(texts[c]);
            it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            it->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            table->setItem(r, c, it);
        }
    }
    m_shownValid[seg] = true;
    m_shownStart[seg] = s.lastStartReg;
    m_shownRegs[seg] = s.lastRegs;
}

void MainWindow::refreshFromSnapshot(bool force)
{
    if (!m_engine || !m_countTable || !m_statTable)
        return;
    const Snapshot s = m_engine->snapshot();
    if (!force && s.frames == m_lastFrames && s.cadence.frames == m_lastRounds &&
        s.recordCount == m_lastRecordCount)
        return;
    const bool recordCountChanged = (s.recordCount != m_lastRecordCount);
    m_lastFrames = s.frames;
    m_lastRounds = s.cadence.frames;
    m_lastRecordCount = s.recordCount;

    auto fillCountRow = [this](int row, const SegmentSnapshot& x) {
        const quint64 n = x.ok + x.timeout + x.crc + x.exception + x.frameErr;
        const QString rate = (n > 0)
            ? QString::number(double(x.ok) * 100.0 / double(n), 'f', 3)
            : QStringLiteral("—");
        const QString vals[7] = {
            QString::number(x.ok), QString::number(x.timeout), QString::number(x.crc),
            QString::number(x.exception), QString::number(x.frameErr),
            QString::number(x.suspicious), rate
        };
        for (int c = 0; c < 7; ++c)
            setCell(m_countTable, row, c, vals[c]);
    };
    fillCountRow(0, s.seg[0]);
    fillCountRow(1, s.seg[1]);
    fillCountRow(2, s.total);
    {
        const InsertSnapshot& x = s.inserted;
        const quint64 n = x.ok + x.timeout + x.crc + x.exception + x.frameErr;
        const QString rate = (n > 0)
            ? QString::number(double(x.ok) * 100.0 / double(n), 'f', 3)
            : QStringLiteral("—");
        const QString vals[7] = {
            QString::number(x.ok), QString::number(x.timeout), QString::number(x.crc),
            QString::number(x.exception), QString::number(x.frameErr),
            QString::number(x.suspicious), rate
        };
        for (int c = 0; c < 7; ++c)
            setCell(m_countTable, 3, c, vals[c]);
    }

    auto fillStatRow = [this](int row, const MetricStat& st) {
        setCell(m_statTable, row, 1, QString::number(st.n));
        if (st.n == 0) {
            for (int c = 2; c < 7; ++c)
                setCell(m_statTable, row, c, QStringLiteral("—"));
        } else {
            const double vals[5] = {st.min, st.avg, st.max, st.p95, st.p99};
            for (int i = 0; i < 5; ++i)
                setCell(m_statTable, row, 2 + i, QString::number(vals[i], 'f', 3));
        }
    };
    int row = 0;
    for (int i = 0; i < kMaxSegments; ++i) {
        fillStatRow(row++, s.seg[i].send);
        fillStatRow(row++, s.seg[i].slaveDelay);
        fillStatRow(row++, s.seg[i].response);
        fillStatRow(row++, s.seg[i].e2e);
    }
    fillStatRow(row++, s.cadence.interval);
    fillStatRow(row++, s.cadence.duration);
    fillStatRow(row++, s.inserted.send);
    fillStatRow(row++, s.inserted.slaveDelay);
    fillStatRow(row++, s.inserted.response);
    fillStatRow(row++, s.inserted.e2e);

    const quint64 intervalN = s.cadence.interval.n;
    const QString overrunRatio = (intervalN > 0)
        ? QString::number(double(s.cadence.overrun) * 100.0 / double(intervalN), 'f', 3) + QLatin1Char('%')
        : QStringLiteral("—");
    const QString lastInterval = (s.cadence.lastIntervalMs >= 0.0)
        ? QString::number(s.cadence.lastIntervalMs, 'f', 3) + QStringLiteral(" ms")
        : QStringLiteral("—");
    if (s.cadence.frames == 0)
        m_roundLabel->setText(QStringLiteral("帧次 — · 超拍 — · 最近间隔 —"));
    else
        m_roundLabel->setText(QStringLiteral("帧次 %1 · 超拍 %2 (%3) · 最近间隔 %4")
                                  .arg(s.cadence.frames)
                                  .arg(s.cadence.overrun)
                                  .arg(overrunRatio)
                                  .arg(lastInterval));

    if (m_insertLastLabel) {
        const InsertSnapshot& ins = s.inserted;
        if (ins.lastFrameWallMs < 0) {
            m_insertLastLabel->setText(QStringLiteral("最近插入: —"));
            m_insertLastLabel->setStyleSheet(QString());
            m_insertLastLabel->setToolTip(QString());
        } else {
            const QString t = QDateTime::fromMSecsSinceEpoch(ins.lastFrameWallMs).toString(QStringLiteral("HH:mm:ss.zzz"));
            QString type = resultText(ins.lastResult);
            if (ins.lastResult == FrameResult::ExceptionCode)
                type = QString::asprintf("异常码 0x%02X", int(ins.lastExceptionCode));
            m_insertLastLabel->setText(
                QStringLiteral("最近插入#%1（常规帧第%2包后）: %3 (%4) · 报文响应时长 %5 ms")
                    .arg(int(ins.lastInsertIndex) + 1)
                    .arg(ins.lastTriggerFrame)
                    .arg(type, t, QString::number(ins.lastResponseMs, 'f', 3)));
            m_insertLastLabel->setStyleSheet(
                QStringLiteral("color: %1;").arg(ins.lastResult == FrameResult::Ok ? QStringLiteral("green") : QStringLiteral("red")));
            m_insertLastLabel->setToolTip(
                QStringLiteral("实际发送: %1\n实际接收: %2")
                    .arg(bytesToHexString(ins.lastRequestRaw), bytesToHexString(ins.lastResponseRaw)));
        }
    }

    for (int i = 0; i < kMaxSegments; ++i)
        updateSegmentView(i, s.seg[i]);

    if (recordCountChanged || force)
        updateExportButton();
}

void MainWindow::notifyInfo(const QString& title, const QString& text)
{
    if (!isVisible())
        return;
    QMessageBox::information(this, title, text);
}

void MainWindow::notifyWarning(const QString& title, const QString& text)
{
    if (!isVisible())
        return;
    QMessageBox::warning(this, title, text);
}

void MainWindow::onRefreshPorts()
{
    if (!m_portCombo)
        return;
    const QString prev = m_portCombo->currentData().toString();
    m_portCombo->clear();
    const auto ports = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo& pi : ports) {
        const QString name = pi.portName();
        QString label = name;
        if (!pi.description().isEmpty())
            label += QStringLiteral(" — ") + pi.description();
        m_portCombo->addItem(label, name);
    }
    const int idx = m_portCombo->findData(prev);
    if (idx >= 0)
        m_portCombo->setCurrentIndex(idx);
}

void MainWindow::updateFtdiLatencyUi()
{
    if (!m_ftdiLatencySpin || !m_ftdiApplyBtn || !m_ftdiStateLabel || !m_portCombo)
        return;

    const QString port = m_portCombo->currentData().toString();
    const bool canEdit = !m_polling;
    m_ftdiSupported = false;

    if (port.isEmpty()) {
        m_ftdiStateLabel->setText(QStringLiteral("—"));
        m_ftdiStateLabel->setStyleSheet(QString());
        m_ftdiLatencySpin->setEnabled(false);
        m_ftdiApplyBtn->setEnabled(false);
        return;
    }

    const FtdiLatency::Info info = FtdiLatency::query(port);
    if (!info.error.isEmpty()) {
        m_ftdiStateLabel->setText(info.error);
        m_ftdiStateLabel->setStyleSheet(QStringLiteral("color: red;"));
        m_ftdiLatencySpin->setEnabled(false);
        m_ftdiApplyBtn->setEnabled(false);
        return;
    }
    if (!info.found) {
        m_ftdiStateLabel->setText(QStringLiteral("非 FTDI 适配器，不支持设置"));
        m_ftdiStateLabel->setStyleSheet(QStringLiteral("color: gray;"));
        m_ftdiLatencySpin->setEnabled(false);
        m_ftdiApplyBtn->setEnabled(false);
        return;
    }

    m_ftdiSupported = true;
    m_ftdiLatencySpin->setValue(info.latencyMs);
    m_ftdiLatencySpin->setEnabled(canEdit);
    m_ftdiApplyBtn->setEnabled(canEdit);
    if (info.latencyMs > 1) {
        m_ftdiStateLabel->setText(
            QStringLiteral("当前 %1 ms（驱动默认 16 ms，建议改 1 ms 以降低 USB 上报等待）").arg(info.latencyMs));
        m_ftdiStateLabel->setStyleSheet(QStringLiteral("color: #b26a00;"));
    } else {
        m_ftdiStateLabel->setText(QStringLiteral("当前 %1 ms（已优化）").arg(info.latencyMs));
        m_ftdiStateLabel->setStyleSheet(QStringLiteral("color: green;"));
    }
}

void MainWindow::onApplyFtdiLatency()
{
    if (m_polling || !m_engine)
        return;
    const QString port = m_portCombo->currentData().toString();
    if (port.isEmpty())
        return;
    const int target = m_ftdiLatencySpin->value();

    const FtdiLatency::Info info = FtdiLatency::query(port);
    if (!info.found) {
        const QString msg = info.error.isEmpty()
            ? QStringLiteral("当前串口不是 FTDI 适配器，无法设置 LatencyTimer。")
            : info.error;
        updateFtdiLatencyUi();
        notifyWarning(QStringLiteral("FTDI 延迟"), msg);
        return;
    }
    if (info.latencyMs == target) {
        notifyInfo(QStringLiteral("FTDI 延迟"),
                   QStringLiteral("%1 当前已是 %2 ms，无需修改。").arg(port).arg(target));
        return;
    }
    // 端口必须处于关闭状态：采集线程仍在跑时拒绝
    if (m_engine->QThread::isRunning()) {
        notifyWarning(QStringLiteral("FTDI 延迟"),
                      QStringLiteral("采集线程仍在运行，请先停止轮询再应用。"));
        return;
    }

    m_ftdiApplyBtn->setEnabled(false);
    m_ftdiLatencySpin->setEnabled(false);
    m_ftdiStateLabel->setText(QStringLiteral("正在应用（需要管理员授权，设备将短暂重启）…"));
    m_ftdiStateLabel->setStyleSheet(QString());
    QApplication::setOverrideCursor(Qt::WaitCursor);

    int exitCode = -1;
    QString err;
    const bool ok = FtdiLatency::setElevated(port, target, 20000, &exitCode, &err);

    QApplication::restoreOverrideCursor();

    if (ok) {
        // 设备重启后重新枚举端口，保持选中项；若端口暂时没回来则短暂重试
        for (int i = 0; i < 10; ++i) {
            QThread::msleep(i == 0 ? 300 : 200);
            onRefreshPorts();
            if (m_portCombo->findData(port) >= 0)
                break;
        }
        updateFtdiLatencyUi();
        notifyInfo(QStringLiteral("FTDI 延迟"),
                   QStringLiteral("%1 已设置为 %2 ms，设备已重启。\n重新点「开始轮询」即可生效；"
                                  "若端口列表异常请点「刷新」。")
                       .arg(port).arg(target));
    } else {
        updateFtdiLatencyUi();
        if (err.isEmpty())
            err = FtdiLatency::exitCodeText(exitCode);
        notifyWarning(QStringLiteral("FTDI 延迟"), err);
    }
}

void MainWindow::onStartClicked()
{
    if (m_polling)
        return;
    PollConfig cfg;
    QString err;
    QWidget* bad = nullptr;
    if (!collectConfig(&cfg, &err, &bad)) {
        if (bad)
            bad->setFocus();
        notifyWarning(QStringLiteral("配置无效"), err);
        return;
    }
    resetDataViews();
    m_lastFrames = 0;
    m_lastRounds = 0;
    m_lastRecordCount = 0;
    m_pendingRunError.clear();
    applyPollingState(true);
    m_engine->start(cfg);
    refreshFromSnapshot(true);
}

void MainWindow::onStopClicked()
{
    if (!m_polling)
        return;
    m_stopBtn->setEnabled(false);
    m_statusLabel->setText(QStringLiteral("状态: 正在停止…"));
    m_engine->requestStop();
}

void MainWindow::onClearClicked()
{
    if (m_polling || m_exporting)
        return;
    m_engine->clearStats();
    resetDataViews();
    m_lastFrames = 0;
    m_lastRounds = 0;
    m_lastRecordCount = 0;
    refreshFromSnapshot(true);
}

void MainWindow::onExportClicked()
{
    if (m_polling || m_exporting)
        return;
    const QString suggested = QDir::homePath() + QStringLiteral("/modbus_poll_") +
        QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss")) + QStringLiteral(".csv");
    QString path = QFileDialog::getSaveFileName(this, QStringLiteral("导出 CSV"), suggested,
                                                QStringLiteral("CSV 文件 (*.csv)"));
    if (path.isEmpty())
        return;
    if (!path.endsWith(QStringLiteral(".csv"), Qt::CaseInsensitive))
        path += QStringLiteral(".csv");
    exportTo(path);
}

void MainWindow::exportTo(const QString& detailPath)
{
    if (m_polling || m_exporting || !m_engine)
        return;
    if (m_exportThread.joinable())
        m_exportThread.join();

    const QVector<FrameRecord> records = m_engine->takeRecords();
    const Snapshot snap = m_engine->snapshot();
    m_exporting = true;
    updateExportButton();

    m_exportThread = std::thread([this, detailPath, records, snap]() {
        const CsvExportResult res = CsvExporter::exportAll(detailPath, records, snap);
        QMetaObject::invokeMethod(this, [this, res]() {
            m_exporting = false;
            updateExportButton();
            if (res.ok) {
                notifyInfo(QStringLiteral("导出完成"),
                           QStringLiteral("帧明细：%1\n汇总：%2").arg(res.detailPath, res.summaryPath));
            } else {
                notifyWarning(QStringLiteral("导出失败"), res.error);
            }
            emit exportFinished(res.ok, res.detailPath, res.summaryPath, res.error);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::onRefreshTimer()
{
    refreshFromSnapshot(false);
}

void MainWindow::onEngineStarted()
{
    m_statusLabel->setText(QStringLiteral("状态: 轮询中"));
}

void MainWindow::onEngineStopped(bool portError, const QString& err)
{
    if (m_engine && m_engine->QThread::isRunning())
        m_engine->wait(2000);
    if (m_polling)
        applyPollingState(false);
    refreshFromSnapshot(true);
    if (portError) {
        const QString msg = err.isEmpty() ? m_pendingRunError : err;
        if (!msg.isEmpty())
            notifyWarning(QStringLiteral("采集未启动 / 已中止"), msg);
    }
}

void MainWindow::onEngineRunError(const QString& err)
{
    m_pendingRunError = err;
}
