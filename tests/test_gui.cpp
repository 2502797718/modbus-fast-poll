#include "ui/MainWindow.h"

#include "protocol/Crc16.h"
#include "protocol/ModbusRtu.h"

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QtTest>

class TestGui : public QObject {
    Q_OBJECT
private slots:
    void defaults();
    void lowerBoundUpdatesAndWarns();
    void collectConfigValidation();
    void insertRulesValidation();
    void crcAutoFill();
    void windowResizableLayout();
    void startWithoutPortStaysStopped();
};

template <typename T>
static T* child(QObject* root, const char* name)
{
    T* w = root->findChild<T*>(QString::fromLatin1(name));
    Q_ASSERT(w);
    return w;
}

void TestGui::defaults()
{
    MainWindow w;
    QCOMPARE(w.windowTitle(), QStringLiteral("Modbus 高速抄表"));
    QVERIFY(w.minimumSizeHint().width() > 0);

    QCOMPARE(child<QComboBox>(&w, "baudCombo")->currentText(), QStringLiteral("115200"));
    QCOMPARE(child<QComboBox>(&w, "parityCombo")->currentIndex(), 0);
    QCOMPARE(child<QComboBox>(&w, "parityCombo")->currentText(), QStringLiteral("无"));
    QCOMPARE(child<QComboBox>(&w, "stopBitsCombo")->currentIndex(), 0);
    QCOMPARE(child<QComboBox>(&w, "stopBitsCombo")->currentText(), QStringLiteral("1"));

    QCOMPARE(child<QSpinBox>(&w, "timeoutSpin")->value(), 100);
    QCOMPARE(child<QSpinBox>(&w, "timeoutSpin")->minimum(), 1);
    QCOMPARE(child<QSpinBox>(&w, "timeoutSpin")->maximum(), 5000);
    QCOMPARE(child<QSpinBox>(&w, "targetPeriodSpin")->value(), 20);
    QCOMPARE(child<QSpinBox>(&w, "targetPeriodSpin")->minimum(), 1);
    QCOMPARE(child<QSpinBox>(&w, "targetPeriodSpin")->maximum(), 60000);

    QVERIFY(child<QCheckBox>(&w, "seg1Enabled")->isChecked());
    QVERIFY(!child<QCheckBox>(&w, "seg2Enabled")->isChecked());
    QCOMPARE(child<QSpinBox>(&w, "seg1Addr")->value(), 1);
    QCOMPARE(child<QSpinBox>(&w, "seg2Addr")->value(), 1);
    QCOMPARE(child<QSpinBox>(&w, "seg1Addr")->minimum(), 1);
    QCOMPARE(child<QSpinBox>(&w, "seg1Addr")->maximum(), 247);
    QCOMPARE(child<QSpinBox>(&w, "seg1Count")->value(), 10);
    QCOMPARE(child<QSpinBox>(&w, "seg1Count")->maximum(), 125);
    QCOMPARE(child<QSpinBox>(&w, "seg2Count")->value(), 10);
    QCOMPARE(child<QLineEdit>(&w, "seg1Start")->text(), QStringLiteral("0x0000"));
    QCOMPARE(child<QLineEdit>(&w, "seg2Start")->text(), QStringLiteral("0x0010"));

    // 初始为已停止状态
    QVERIFY(child<QPushButton>(&w, "startBtn")->isEnabled());
    QVERIFY(!child<QPushButton>(&w, "stopBtn")->isEnabled());
    QVERIFY(!child<QPushButton>(&w, "exportBtn")->isEnabled());
    QCOMPARE(child<QLabel>(&w, "statusLabel")->text(), QStringLiteral("状态: 已停止"));
    QCOMPARE(child<QLabel>(&w, "roundLabel")->text(), QStringLiteral("帧次 — · 超拍 — · 最近间隔 —"));
    QCOMPARE(child<QLabel>(&w, "resultLabel1")->text(), QStringLiteral("最近结果: —"));
    QCOMPARE(child<QLabel>(&w, "resultLabel2")->text(), QStringLiteral("最近结果: —"));
    QCOMPARE(child<QTableWidget>(&w, "regTable1")->rowCount(), 0);
    QCOMPARE(child<QTableWidget>(&w, "regTable2")->rowCount(), 0);
    // 实时数据表包含浮点值解析列
    auto* rt1 = child<QTableWidget>(&w, "regTable1");
    QCOMPARE(rt1->columnCount(), 4);
    QCOMPARE(rt1->horizontalHeaderItem(3)->text(), QStringLiteral("浮点值"));
}

void TestGui::lowerBoundUpdatesAndWarns()
{
    MainWindow w;
    QLabel* lb = child<QLabel>(&w, "lowerBoundLabel");
    // 默认：115200，单段 10 个：(13+20)*10/115200*1000 + 1.75 = 4.615 ms
    QVERIFY2(lb->text().contains(QStringLiteral("4.61")) || lb->text().contains(QStringLiteral("4.62")),
             qPrintable(lb->text()));
    QVERIFY(!lb->styleSheet().contains(QStringLiteral("red")));

    // 启用段2：目标周期按单帧计，下界取各段最大值，不随段数翻倍（仍约 4.62 ms）
    child<QCheckBox>(&w, "seg2Enabled")->setChecked(true);
    QVERIFY2(lb->text().contains(QStringLiteral("4.61")) || lb->text().contains(QStringLiteral("4.62")),
             qPrintable(lb->text()));
    QVERIFY(!lb->styleSheet().contains(QStringLiteral("red")));

    // 9600 波特率：单帧为 (13+20)*10/9600*1000 + T3.5 = 34.375+3.6458≈38.02 > 20 → 红字告警
    child<QComboBox>(&w, "baudCombo")->setCurrentText(QStringLiteral("9600"));
    QVERIFY2(lb->text().contains(QStringLiteral("目标周期低于单帧线速下界")), qPrintable(lb->text()));
    QVERIFY2(lb->text().contains(QStringLiteral("38.0")), qPrintable(lb->text()));
    QVERIFY(lb->styleSheet().contains(QStringLiteral("red")));

    // 调大目标周期后告警解除
    child<QSpinBox>(&w, "targetPeriodSpin")->setValue(100);
    QVERIFY(!lb->styleSheet().contains(QStringLiteral("red")));
    QVERIFY(lb->text().contains(QStringLiteral("理论最短单帧")));

    // 无效波特率
    child<QComboBox>(&w, "baudCombo")->setCurrentText(QStringLiteral("abc"));
    QVERIFY(lb->text().contains(QStringLiteral("波特率无效")));
}

void TestGui::collectConfigValidation()
{
    MainWindow w;
    QComboBox* port = child<QComboBox>(&w, "portCombo");
    port->clear();
    port->addItem(QStringLiteral("COMX — 模拟"), QStringLiteral("COMX"));

    PollConfig cfg;
    QString err;
    QWidget* bad = nullptr;
    QVERIFY(w.collectConfig(&cfg, &err, &bad));
    QCOMPARE(cfg.serial.portName, QStringLiteral("COMX"));

    // 起始寄存器：十进制与十六进制
    child<QLineEdit>(&w, "seg1Start")->setText(QStringLiteral("0x1F40"));
    QVERIFY(w.collectConfig(&cfg, &err, &bad));
    QCOMPARE(cfg.seg[0].startReg, quint16(0x1F40));

    child<QLineEdit>(&w, "seg1Start")->setText(QStringLiteral("65535"));
    QVERIFY(w.collectConfig(&cfg, &err, &bad));
    QCOMPARE(cfg.seg[0].startReg, quint16(65535));

    // 越界十进制（程序化设置绕过校验器后 collectConfig 仍须拒绝）
    child<QLineEdit>(&w, "seg1Start")->setText(QStringLiteral("70000"));
    QVERIFY(!w.collectConfig(&cfg, &err, &bad));
    QCOMPARE(bad, static_cast<QWidget*>(child<QLineEdit>(&w, "seg1Start")));
    QVERIFY(err.contains(QStringLiteral("起始寄存器")));

    // 非法十六进制字符
    child<QLineEdit>(&w, "seg1Start")->setText(QStringLiteral("0xZZZZ"));
    QVERIFY(!w.collectConfig(&cfg, &err, &bad));
    QVERIFY(err.contains(QStringLiteral("起始寄存器")));

    child<QLineEdit>(&w, "seg1Start")->setText(QStringLiteral("0x0000"));

    // 启用段2但起始寄存器非法 → 指向段2
    child<QCheckBox>(&w, "seg2Enabled")->setChecked(true);
    child<QLineEdit>(&w, "seg2Start")->setText(QStringLiteral("0x10000"));
    QVERIFY(!w.collectConfig(&cfg, &err, &bad));
    QCOMPARE(bad, static_cast<QWidget*>(child<QLineEdit>(&w, "seg2Start")));
    QVERIFY(err.contains(QStringLiteral("段2")));
    child<QLineEdit>(&w, "seg2Start")->setText(QStringLiteral("0x0010"));

    // 两段都启用时校验通过
    QVERIFY(w.collectConfig(&cfg, &err, &bad));
    QVERIFY(cfg.seg[1].enabled);
    QCOMPARE(cfg.seg[1].startReg, quint16(0x0010));

    // 停用段2后其非法起始寄存器不阻塞
    child<QCheckBox>(&w, "seg2Enabled")->setChecked(false);
    child<QLineEdit>(&w, "seg2Start")->setText(QStringLiteral("bad"));
    QVERIFY(w.collectConfig(&cfg, &err, &bad));

    // 两段都停用 → 拒绝
    child<QCheckBox>(&w, "seg1Enabled")->setChecked(false);
    QVERIFY(!w.collectConfig(&cfg, &err, &bad));
    QVERIFY(err.contains(QStringLiteral("至少启用一个")));
    QCOMPARE(bad, static_cast<QWidget*>(child<QCheckBox>(&w, "seg1Enabled")));

    // 波特率非法 → 拒绝并指向波特率
    child<QCheckBox>(&w, "seg1Enabled")->setChecked(true);
    child<QLineEdit>(&w, "seg1Start")->setText(QStringLiteral("0x0000"));
    child<QComboBox>(&w, "baudCombo")->setCurrentText(QStringLiteral("xyz"));
    QVERIFY(!w.collectConfig(&cfg, &err, &bad));
    QCOMPARE(bad, static_cast<QWidget*>(child<QComboBox>(&w, "baudCombo")));
    QVERIFY(err.contains(QStringLiteral("波特率")));

    // 奇校验 + 2 停止位
    child<QComboBox>(&w, "baudCombo")->setCurrentText(QStringLiteral("19200"));
    child<QComboBox>(&w, "parityCombo")->setCurrentIndex(1);
    child<QComboBox>(&w, "stopBitsCombo")->setCurrentIndex(1);
    QVERIFY(w.collectConfig(&cfg, &err, &bad));
    QVERIFY(cfg.serial.parity == Parity::Odd);
    QVERIFY(cfg.serial.stopBits == StopBits::Two);
    QCOMPARE(cfg.serial.baudRate, qint32(19200));
}

void TestGui::insertRulesValidation()
{
    MainWindow w;
    QComboBox* port = child<QComboBox>(&w, "portCombo");
    port->clear();
    port->addItem(QStringLiteral("COMX — 模拟"), QStringLiteral("COMX"));

    // 默认：4 条规则均未启用、触发帧号默认 1、预填 4 条 DO 控制默认报文且校验合法、最近插入 —
    const QStringList defaultFrames = {
        QStringLiteral("01 05 00 00 FF 00 8C 3A"), // DO1 闭合
        QStringLiteral("01 05 00 00 00 00 CD CA"), // DO1 断开
        QStringLiteral("01 05 00 01 FF 00 DD FA"), // DO2 闭合
        QStringLiteral("01 05 00 01 00 00 9C 0A")  // DO2 断开
    };
    for (int i = 1; i <= kMaxInsertRules; ++i) {
        const QString prefix = QStringLiteral("insert%1").arg(i);
        QVERIFY(!child<QCheckBox>(&w, (prefix + "Enabled").toLatin1().constData())->isChecked());
        QCOMPARE(child<QSpinBox>(&w, (prefix + "Trigger").toLatin1().constData())->value(), 1);
        QCOMPARE(child<QLineEdit>(&w, (prefix + "Hex").toLatin1().constData())->text(), defaultFrames.at(i - 1));
        QLabel* st = child<QLabel>(&w, (prefix + "State").toLatin1().constData());
        QVERIFY2(st->text().contains(QStringLiteral("合法")), qPrintable(st->text()));
        QVERIFY2(st->text().contains(QStringLiteral("写单线圈")), qPrintable(st->text()));
        QVERIFY(st->styleSheet().contains(QStringLiteral("green")));
    }
    QCOMPARE(child<QLabel>(&w, "insertLastLabel")->text(), QStringLiteral("最近插入: —"));

    QCheckBox* en1 = child<QCheckBox>(&w, "insert1Enabled");
    QSpinBox* trig1 = child<QSpinBox>(&w, "insert1Trigger");
    QLineEdit* hex1 = child<QLineEdit>(&w, "insert1Hex");
    QLabel* state1 = child<QLabel>(&w, "insert1State");

    // 合法报文：自动校验并显示含义与期望响应长度
    hex1->setText(QStringLiteral("01 03 00 00 00 0A C5 CD"));
    QVERIFY2(state1->text().contains(QStringLiteral("合法")), qPrintable(state1->text()));
    QVERIFY2(state1->text().contains(QStringLiteral("读保持寄存器")), qPrintable(state1->text()));
    QVERIFY2(state1->text().contains(QStringLiteral("期望响应 25 字节")), qPrintable(state1->text()));
    QVERIFY(state1->styleSheet().contains(QStringLiteral("green")));
    QVERIFY(state1->toolTip().contains(QStringLiteral("报文校验通过")));
    QVERIFY(state1->toolTip().contains(QStringLiteral("8 字节")));
    QVERIFY(state1->toolTip().contains(QStringLiteral("异常响应：5 字节")));

    // 启用后进入配置
    en1->setChecked(true);
    trig1->setValue(2);
    PollConfig cfg;
    QString err;
    QWidget* bad = nullptr;
    QVERIFY2(w.collectConfig(&cfg, &err, &bad), qPrintable(err));
    QVERIFY(cfg.insert[0].enabled);
    QCOMPARE(cfg.insert[0].triggerFrame, quint64(2));
    QCOMPARE(cfg.insert[0].request, QByteArray::fromHex("01030000000AC5CD"));
    QVERIFY(!cfg.insert[1].enabled);
    QVERIFY(cfg.insert[1].request.isEmpty());

    // CRC 错误：状态红字 + 配置拒绝并指向报文输入框
    hex1->setText(QStringLiteral("01 03 00 00 00 0A C5 CE"));
    QVERIFY2(state1->text().contains(QStringLiteral("错误")), qPrintable(state1->text()));
    QVERIFY2(state1->text().contains(QStringLiteral("CRC 校验失败")), qPrintable(state1->text()));
    QVERIFY(state1->styleSheet().contains(QStringLiteral("red")));
    QVERIFY(!w.collectConfig(&cfg, &err, &bad));
    QVERIFY2(err.contains(QStringLiteral("插入#1")), qPrintable(err));
    QVERIFY2(err.contains(QStringLiteral("CRC")), qPrintable(err));
    QCOMPARE(bad, static_cast<QWidget*>(hex1));

    // 非法 HEX 字符 / 奇数长度
    hex1->setText(QStringLiteral("01 ZZ"));
    QVERIFY(state1->text().contains(QStringLiteral("非十六进制")));
    QVERIFY(!w.collectConfig(&cfg, &err, &bad));
    hex1->setText(QStringLiteral("01 0"));
    QVERIFY(state1->text().contains(QStringLiteral("偶数")));
    QVERIFY(!w.collectConfig(&cfg, &err, &bad));

    // 启用但为空 → 拒绝
    hex1->setText(QString());
    QVERIFY(state1->text().contains(QStringLiteral("未填写报文")));
    QVERIFY(!w.collectConfig(&cfg, &err, &bad));
    QCOMPARE(bad, static_cast<QWidget*>(hex1));

    // 写单寄存器回显报文
    QByteArray w06 = QByteArray::fromHex("010600011234");
    appendCrc(w06);
    hex1->setText(bytesToHexString(w06));
    QVERIFY2(state1->text().contains(QStringLiteral("合法")), qPrintable(state1->text()));
    QVERIFY(state1->text().contains(QStringLiteral("写单寄存器")));
    QVERIFY(state1->text().contains(QStringLiteral("期望响应 8 字节")));
    QVERIFY2(w.collectConfig(&cfg, &err, &bad), qPrintable(err));
    QCOMPARE(cfg.insert[0].request, w06);

    // 不支持的功能码
    QByteArray badFc = QByteArray::fromHex("012B00000001");
    appendCrc(badFc);
    hex1->setText(bytesToHexString(badFc));
    QVERIFY(state1->text().contains(QStringLiteral("不支持的功能码")));
    QVERIFY(!w.collectConfig(&cfg, &err, &bad));

    // 未启用的规则即使内容非法也不阻塞配置（仍会实时提示校验错误）
    en1->setChecked(false);
    hex1->setText(QStringLiteral("ZZ"));
    QVERIFY(state1->text().contains(QStringLiteral("错误")));
    QVERIFY2(w.collectConfig(&cfg, &err, &bad), qPrintable(err));
    QVERIFY(!cfg.insert[0].enabled);
    QVERIFY(cfg.insert[0].request.isEmpty());

    // 第 2 条规则校验失败时指向对应输入框
    child<QCheckBox>(&w, "insert2Enabled")->setChecked(true);
    child<QLineEdit>(&w, "insert2Hex")->setText(QStringLiteral("01 03 00 00 00 0A C5 CE"));
    QVERIFY(!w.collectConfig(&cfg, &err, &bad));
    QVERIFY(err.contains(QStringLiteral("插入#2")));
    QCOMPARE(bad, static_cast<QWidget*>(child<QLineEdit>(&w, "insert2Hex")));
}

void TestGui::crcAutoFill()
{
    MainWindow w;
    QLineEdit* hex1 = child<QLineEdit>(&w, "insert1Hex");
    QLabel* state1 = child<QLabel>(&w, "insert1State");
    QPushButton* crc1 = child<QPushButton>(&w, "insert1CrcBtn");

    // 6 字节纯数据（无 CRC）→ 末尾追加 2 字节 CRC
    hex1->setText(QStringLiteral("01 05 00 00 FF 00"));
    QVERIFY(!state1->text().contains(QStringLiteral("合法")));
    crc1->click();
    QCOMPARE(hex1->text(), QStringLiteral("01 05 00 00 FF 00 8C 3A"));
    QVERIFY2(state1->text().contains(QStringLiteral("合法")), qPrintable(state1->text()));
    QVERIFY(state1->text().contains(QStringLiteral("写单线圈")));

    // 改了数据内容（DO1 断开）→ 按新内容追加 CRC
    hex1->setText(QStringLiteral("01 05 00 00 00 00"));
    crc1->click();
    QCOMPARE(hex1->text(), QStringLiteral("01 05 00 00 00 00 CD CA"));
    QVERIFY(state1->text().contains(QStringLiteral("合法")));

    // 读保持寄存器：输入 6 字节数据 → 追加 CRC
    hex1->setText(QStringLiteral("01 03 00 00 00 0A"));
    crc1->click();
    QCOMPARE(hex1->text(), QStringLiteral("01 03 00 00 00 0A C5 CD"));
    QVERIFY(state1->text().contains(QStringLiteral("合法")));

    // 0x10 写多寄存器：11 字节数据 → 追加 CRC → 13 字节合法完整帧
    hex1->setText(QStringLiteral("01 10 00 00 00 02 04 00 01 00 02"));
    crc1->click();
    QByteArray fixed;
    QVERIFY(parseHexBytes(hex1->text(), &fixed, nullptr));
    QCOMPARE(fixed.size(), 13);
    QVERIFY2(state1->text().contains(QStringLiteral("合法")), qPrintable(state1->text()));
    QVERIFY(state1->text().contains(QStringLiteral("写多寄存器")));

    // 纯追加：输入已含 CRC 的 8 字节帧再点一次 → 变成 10 字节（不做替换/去重）
    hex1->setText(QStringLiteral("01 05 00 00 FF 00 8C 3A"));
    crc1->click();
    QByteArray appended;
    QVERIFY(parseHexBytes(hex1->text(), &appended, nullptr));
    QCOMPARE(appended.size(), 10);
    QCOMPARE(appended.left(8), QByteArray::fromHex("01050000FF008C3A"));

    // 不支持的功能码也会只在末尾追加 2 字节，不做功能码判断
    hex1->setText(QStringLiteral("01 2B 00 00 00 01"));
    crc1->click();
    QByteArray unknownOut;
    QVERIFY(parseHexBytes(hex1->text(), &unknownOut, nullptr));
    QCOMPARE(unknownOut.size(), 8);
    QCOMPARE(unknownOut.left(6), QByteArray::fromHex("012B00000001"));
}

void TestGui::windowResizableLayout()
{
    MainWindow w;
    auto* scroll = child<QScrollArea>(&w, "configScroll");
    QVERIFY(scroll->widgetResizable());
    QVERIFY(scroll->widget() != nullptr);
    auto* rootSplitter = child<QSplitter>(&w, "rootSplitter");
    QCOMPARE(rootSplitter->count(), 2);
    QVERIFY(!rootSplitter->childrenCollapsible());
    auto* resultSplitter = child<QSplitter>(&w, "mainSplitter");
    QCOMPARE(resultSplitter->count(), 2);
    QVERIFY(!resultSplitter->childrenCollapsible());

    // 校验结果文字很长时，不应把窗口最小宽度撑爆（以前 QLabel 会把整行撑到上千像素）
    const QString longText = QStringLiteral("01 03 00 00 00 0A C5 CE");
    child<QLineEdit>(&w, "insert1Hex")->setText(longText);
    QVERIFY2(w.minimumSizeHint().width() <= 900,
             qPrintable(QStringLiteral("minWidth=%1").arg(w.minimumSizeHint().width())));
    QVERIFY2(w.minimumSizeHint().height() <= 600,
             qPrintable(QStringLiteral("minHeight=%1").arg(w.minimumSizeHint().height())));

    // 主分隔条（配置区 / 结果区）可拖拽改变占比
    w.show();
    w.resize(1000, 800);
    QTest::qWait(30);
    const QList<int> before = rootSplitter->sizes();
    QVERIFY(before.size() == 2);
    QVERIFY(before.at(0) > 0 && before.at(1) > 0);
    const QList<int> moved = {qMax(1, before.at(0) - 30), before.at(1) + 30};
    rootSplitter->setSizes(moved);
    QTest::qWait(30);
    const QList<int> after = rootSplitter->sizes();
    QVERIFY2(after.at(0) < before.at(0),
             qPrintable(QStringLiteral("before=%1 after=%2").arg(before.at(0)).arg(after.at(0))));

    // 缩小窗口时不应被内容卡住
    w.resize(760, 560);
    QTest::qWait(30);
    QVERIFY2(w.width() <= 760, qPrintable(QStringLiteral("width=%1").arg(w.width())));
    QVERIFY2(w.height() <= 560, qPrintable(QStringLiteral("height=%1").arg(w.height())));
    w.hide();
}

void TestGui::startWithoutPortStaysStopped()
{
    MainWindow w;
    QComboBox* port = child<QComboBox>(&w, "portCombo");
    port->clear();
    child<QPushButton>(&w, "startBtn")->click();
    QCOMPARE(child<QLabel>(&w, "statusLabel")->text(), QStringLiteral("状态: 已停止"));
    QVERIFY(child<QPushButton>(&w, "startBtn")->isEnabled());
    QVERIFY(!child<QPushButton>(&w, "stopBtn")->isEnabled());
    // 校验失败不应破坏配置控件可用性
    QVERIFY(port->isEnabled());
    QVERIFY(child<QCheckBox>(&w, "seg1Enabled")->isEnabled());
}

QTEST_MAIN(TestGui)
#include "test_gui.moc"
