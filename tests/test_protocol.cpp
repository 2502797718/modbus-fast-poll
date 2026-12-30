#include "protocol/Crc16.h"
#include "protocol/ModbusRtu.h"

#include <QtTest>

#include <cmath>
#include <limits>

namespace {

// 独立按位 CRC 实现（不查表），用于交叉校验查表结果
quint16 bitwiseCrc(const QByteArray& data)
{
    quint16 crc = 0xFFFF;
    for (char ch : data) {
        crc ^= static_cast<quint8>(ch);
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 0x0001u)
                crc = static_cast<quint16>((crc >> 1) ^ 0xA001u);
            else
                crc = static_cast<quint16>(crc >> 1);
        }
    }
    return crc;
}

QByteArray makeResponse(quint8 addr, quint16 count, quint16 baseValue)
{
    QByteArray f;
    f.append(static_cast<char>(addr));
    f.append(static_cast<char>(0x03));
    f.append(static_cast<char>(2 * int(count)));
    for (int i = 0; i < int(count); ++i) {
        const quint16 v = static_cast<quint16>(baseValue + i);
        f.append(static_cast<char>((v >> 8) & 0xFF));
        f.append(static_cast<char>(v & 0xFF));
    }
    appendCrc(f);
    return f;
}

QByteArray makeException(quint8 addr, quint8 code)
{
    QByteArray f;
    f.append(static_cast<char>(addr));
    f.append(static_cast<char>(0x83));
    f.append(static_cast<char>(code));
    appendCrc(f);
    return f;
}

} // namespace

class TestProtocol : public QObject {
    Q_OBJECT
private slots:
    void crcKnownVector();
    void crcCrossCheckBitwise();
    void buildReadHoldingByteOrder();
    void expectedResponseLength_data();
    void expectedResponseLength();
    void parseSuccess();
    void parseAllFfffData();
    void parseCrcError();
    void parseException();
    void parseExceptionCrcError();
    void parseAddressMismatch();
    void parseFunctionMismatch();
    void parseByteCountMismatch();
    void parseShortFrame();
    void hexParseAndFormat();
    void analyzeRequestValid();
    void analyzeRequestErrors();
    void appendCrcBehavior();
    void float32Parsing();
    void parseCustomResponses();
};

void TestProtocol::crcKnownVector()
{
    const QByteArray payload = QByteArray::fromHex("01030000000A");
    const quint16 crc = modbusCrc16(reinterpret_cast<const quint8*>(payload.constData()), payload.size());
    QCOMPARE(crc, quint16(0xCDC5));

    QByteArray adu = buildReadHolding(1, 0x0000, 10);
    QCOMPARE(adu, QByteArray::fromHex("01030000000AC5CD"));
    QCOMPARE(adu.size(), 8);
    QVERIFY(crcValid(adu));

    QByteArray appended = payload;
    appendCrc(appended);
    QCOMPARE(appended, QByteArray::fromHex("01030000000AC5CD"));
}

void TestProtocol::crcCrossCheckBitwise()
{
    const QList<QByteArray> samples = {
        QByteArray(""),
        QByteArray::fromHex("00"),
        QByteArray::fromHex("FF"),
        QByteArray::fromHex("01030000000A"),
        QByteArray::fromHex("110300010002"),
        QByteArray::fromHex("F703007B007B"),
        QByteArray::fromHex("010300040008123456789ABCDEF0"),
        QByteArray::fromHex("01038302"),
    };
    for (const QByteArray& s : samples) {
        const quint16 expected = bitwiseCrc(s) & 0xFFFF;
        const quint16 actual = modbusCrc16(reinterpret_cast<const quint8*>(s.constData()), s.size());
        QCOMPARE(actual, expected);
    }
}

void TestProtocol::buildReadHoldingByteOrder()
{
    const QByteArray a = buildReadHolding(0x11, 0x1234, 0x007B);
    QCOMPARE(a.size(), 8);
    QCOMPARE(static_cast<quint8>(a.at(0)), quint8(0x11));
    QCOMPARE(static_cast<quint8>(a.at(1)), quint8(0x03));
    QCOMPARE(static_cast<quint8>(a.at(2)), quint8(0x12));
    QCOMPARE(static_cast<quint8>(a.at(3)), quint8(0x34));
    QCOMPARE(static_cast<quint8>(a.at(4)), quint8(0x00));
    QCOMPARE(static_cast<quint8>(a.at(5)), quint8(0x7B));
    QVERIFY(crcValid(a));
    const quint16 crc = bitwiseCrc(a.left(6)) & 0xFFFF;
    QCOMPARE(static_cast<quint8>(a.at(6)), quint8(crc & 0xFF));
    QCOMPARE(static_cast<quint8>(a.at(7)), quint8((crc >> 8) & 0xFF));
}

void TestProtocol::expectedResponseLength_data()
{
    QTest::addColumn<QByteArray>("partial");
    QTest::addColumn<int>("expected");

    QTest::newRow("empty") << QByteArray() << (5 + 2 * 10);
    QTest::newRow("one byte") << QByteArray::fromHex("01") << (5 + 2 * 10);
    QTest::newRow("normal header") << QByteArray::fromHex("0103") << (5 + 2 * 10);
    QTest::newRow("exception header") << QByteArray::fromHex("0183") << 5;
    QTest::newRow("wrong addr exception fc") << QByteArray::fromHex("0283") << (5 + 2 * 10);
    QTest::newRow("noise") << QByteArray::fromHex("FFFF") << (5 + 2 * 10);
    QTest::newRow("normal count 1") << QByteArray::fromHex("0103") << (5 + 2 * 1);
}

void TestProtocol::expectedResponseLength()
{
    QFETCH(QByteArray, partial);
    QFETCH(int, expected);
    const int count = (expected == 5) ? 10 : ((expected - 5) / 2);
    QCOMPARE(::expectedResponseLength(partial, 1, quint16(count)), expected);
}

void TestProtocol::parseSuccess()
{
    const QByteArray raw = makeResponse(1, 4, 0x08FD);
    QVector<quint16> regs;
    quint8 exc = 0xAA;
    const FrameResult r = parseReadHolding(raw, 1, 4, &regs, &exc);
    QCOMPARE(r, FrameResult::Ok);
    QCOMPARE(exc, quint8(0));
    QCOMPARE(regs.size(), 4);
    QCOMPARE(regs.at(0), quint16(0x08FD));
    QCOMPARE(regs.at(1), quint16(0x08FE));
    QCOMPARE(regs.at(2), quint16(0x08FF));
    QCOMPARE(regs.at(3), quint16(0x0900));
}

void TestProtocol::parseAllFfffData()
{
    QByteArray raw;
    raw.append(static_cast<char>(1));
    raw.append(static_cast<char>(0x03));
    raw.append(static_cast<char>(4));
    raw.append(char(0xFF));
    raw.append(char(0xFF));
    raw.append(char(0xFF));
    raw.append(char(0xFF));
    appendCrc(raw);

    QVector<quint16> regs;
    QCOMPARE(parseReadHolding(raw, 1, 2, &regs, nullptr), FrameResult::Ok);
    QCOMPARE(regs.size(), 2);
    QCOMPARE(regs.at(0), quint16(0xFFFF));
    QCOMPARE(regs.at(1), quint16(0xFFFF));
}

void TestProtocol::parseCrcError()
{
    QByteArray raw = makeResponse(1, 2, 0x1000);
    raw[raw.size() - 1] = static_cast<char>(static_cast<quint8>(raw.at(raw.size() - 1)) ^ 0x01);
    QVector<quint16> regs;
    regs.append(quint16(0xBEEF));
    quint8 exc = 0x55;
    const FrameResult r = parseReadHolding(raw, 1, 2, &regs, &exc);
    QCOMPARE(r, FrameResult::CrcError);
    QVERIFY(regs.isEmpty());
    QCOMPARE(exc, quint8(0));

    // 数据字节被改也必须是 CRC 错
    QByteArray raw2 = makeResponse(1, 2, 0x1000);
    raw2[3] = static_cast<char>(static_cast<quint8>(raw2.at(3)) ^ 0x80);
    QCOMPARE(parseReadHolding(raw2, 1, 2, nullptr, nullptr), FrameResult::CrcError);
}

void TestProtocol::parseException()
{
    const QByteArray raw = makeException(7, 0x02);
    QVector<quint16> regs;
    regs.append(quint16(0x1111));
    quint8 exc = 0;
    const FrameResult r = parseReadHolding(raw, 7, 10, &regs, &exc);
    QCOMPARE(r, FrameResult::ExceptionCode);
    QCOMPARE(exc, quint8(0x02));
    QVERIFY(regs.isEmpty());
}

void TestProtocol::parseExceptionCrcError()
{
    QByteArray raw = makeException(7, 0x02);
    raw[2] = static_cast<char>(0x03); // 异常码被改，地址/功能码/长度不变，CRC 失效
    quint8 exc = 0x77;
    QCOMPARE(parseReadHolding(raw, 7, 10, nullptr, &exc), FrameResult::CrcError);
    QCOMPARE(exc, quint8(0));
}

void TestProtocol::parseAddressMismatch()
{
    const QByteArray raw = makeResponse(2, 2, 0x1000);
    QCOMPARE(parseReadHolding(raw, 1, 2, nullptr, nullptr), FrameResult::FrameError);
}

void TestProtocol::parseFunctionMismatch()
{
    QByteArray raw = makeResponse(1, 2, 0x1000);
    raw[1] = static_cast<char>(0x04);
    // 重新计算 CRC，确保失败原因不是 CRC 错
    raw.chop(2);
    appendCrc(raw);
    QCOMPARE(parseReadHolding(raw, 1, 2, nullptr, nullptr), FrameResult::FrameError);
}

void TestProtocol::parseByteCountMismatch()
{
    QByteArray raw = makeResponse(1, 2, 0x1000);
    raw[2] = static_cast<char>(3); // 应为 4
    raw.chop(2);
    appendCrc(raw);
    QCOMPARE(parseReadHolding(raw, 1, 2, nullptr, nullptr), FrameResult::FrameError);
}

void TestProtocol::parseShortFrame()
{
    const QByteArray full = makeResponse(1, 2, 0x1000);
    QCOMPARE(parseReadHolding(full.left(full.size() - 1), 1, 2, nullptr, nullptr), FrameResult::FrameError);
    QCOMPARE(parseReadHolding(QByteArray(), 1, 2, nullptr, nullptr), FrameResult::FrameError);
    QCOMPARE(parseReadHolding(QByteArray::fromHex("0103"), 1, 2, nullptr, nullptr), FrameResult::FrameError);
}

void TestProtocol::hexParseAndFormat()
{
    QByteArray out;
    QString err;
    QVERIFY(parseHexBytes(QStringLiteral("01 03 00 00 00 0A C5 CD"), &out, &err));
    QCOMPARE(out, QByteArray::fromHex("01030000000AC5CD"));
    QCOMPARE(bytesToHexString(out), QStringLiteral("01 03 00 00 00 0A C5 CD"));

    QVERIFY(parseHexBytes(QStringLiteral("0x01,0x03;0x00:0x00-0x00_0A c5cd"), &out, &err));
    QCOMPARE(out, QByteArray::fromHex("01030000000AC5CD"));

    QVERIFY(!parseHexBytes(QStringLiteral(""), &out, &err));
    QVERIFY(err.contains(QStringLiteral("为空")));
    QVERIFY(!parseHexBytes(QStringLiteral("01 0"), &out, &err));
    QVERIFY(err.contains(QStringLiteral("偶数")));
    QVERIFY(!parseHexBytes(QStringLiteral("01 ZZ"), &out, &err));
    QVERIFY(err.contains(QStringLiteral("非十六进制")));
}

void TestProtocol::analyzeRequestValid()
{
    ModbusRequestInfo i = analyzeModbusRequest(buildReadHolding(1, 0x0000, 10));
    QVERIFY2(i.valid, qPrintable(i.error));
    QCOMPARE(i.slaveAddr, quint8(1));
    QCOMPARE(i.function, quint8(0x03));
    QCOMPARE(i.address, quint16(0x0000));
    QCOMPARE(i.quantity, quint16(10));
    QCOMPARE(i.expectedNormalLength, 25);
    QVERIFY(i.summary.contains(QStringLiteral("读保持寄存器")));
    QVERIFY(i.summary.contains(QStringLiteral("期望响应 25 字节")));

    QByteArray r04 = QByteArray::fromHex("010400100002");
    appendCrc(r04);
    i = analyzeModbusRequest(r04);
    QVERIFY(i.valid);
    QCOMPARE(i.function, quint8(0x04));
    QCOMPARE(i.expectedNormalLength, 9);
    QVERIFY(i.summary.contains(QStringLiteral("读输入寄存器")));

    QByteArray r01 = QByteArray::fromHex("010100000010");
    appendCrc(r01);
    i = analyzeModbusRequest(r01);
    QVERIFY(i.valid);
    QCOMPARE(i.expectedNormalLength, 7); // 5 + ceil(16/8)

    QByteArray r02 = QByteArray::fromHex("010200000001");
    appendCrc(r02);
    i = analyzeModbusRequest(r02);
    QVERIFY(i.valid);
    QCOMPARE(i.expectedNormalLength, 6);

    QByteArray r05 = QByteArray::fromHex("01050000FF00");
    appendCrc(r05);
    i = analyzeModbusRequest(r05);
    QVERIFY(i.valid);
    QCOMPARE(i.expectedNormalLength, 8);

    QByteArray r05bad = QByteArray::fromHex("010500001234");
    appendCrc(r05bad);
    i = analyzeModbusRequest(r05bad);
    QVERIFY(!i.valid);
    QVERIFY(i.error.contains(QStringLiteral("写单线圈值无效")));

    QByteArray r06 = QByteArray::fromHex("010600011234");
    appendCrc(r06);
    i = analyzeModbusRequest(r06);
    QVERIFY(i.valid);
    QCOMPARE(i.function, quint8(0x06));
    QCOMPARE(i.address, quint16(0x0001));
    QCOMPARE(i.quantity, quint16(0x1234));
    QCOMPARE(i.expectedNormalLength, 8);
    QVERIFY(i.summary.contains(QStringLiteral("写单寄存器")));

    // 0x10 写多寄存器：addr1, start 0, qty 2, byteCount 4, data 4 bytes
    QByteArray r10 = QByteArray::fromHex("0110000000020400010002");
    appendCrc(r10);
    i = analyzeModbusRequest(r10);
    QVERIFY(i.valid);
    QCOMPARE(i.function, quint8(0x10));
    QCOMPARE(i.expectedNormalLength, 8);

    // 0x0F 写多线圈：addr1, start 0, qty 9 → 2 字节
    QByteArray r0f = QByteArray::fromHex("010F0000000902FF01");
    appendCrc(r0f);
    i = analyzeModbusRequest(r0f);
    QVERIFY(i.valid);
    QCOMPARE(i.function, quint8(0x0F));
    QCOMPARE(i.expectedNormalLength, 8);
}

void TestProtocol::analyzeRequestErrors()
{
    QByteArray bad = buildReadHolding(1, 0, 10);
    bad[bad.size() - 1] = static_cast<char>(static_cast<quint8>(bad.at(bad.size() - 1)) ^ 0xFF);
    ModbusRequestInfo i = analyzeModbusRequest(bad);
    QVERIFY(!i.valid);
    QVERIFY(i.error.contains(QStringLiteral("CRC 校验失败")));

    i = analyzeModbusRequest(QByteArray::fromHex("0103"));
    QVERIFY(!i.valid);
    QVERIFY(i.error.contains(QStringLiteral("过短")));
    i = analyzeModbusRequest(QByteArray(257, char(0)));
    QVERIFY(!i.valid);
    QVERIFY(i.error.contains(QStringLiteral("过长")));

    QByteArray a0 = QByteArray::fromHex("000300000001");
    appendCrc(a0);
    i = analyzeModbusRequest(a0);
    QVERIFY(!i.valid);
    QVERIFY(i.error.contains(QStringLiteral("从站地址无效")));

    QByteArray short03 = QByteArray::fromHex("0103000000");
    appendCrc(short03);
    i = analyzeModbusRequest(short03);
    QVERIFY(!i.valid);
    QVERIFY(i.error.contains(QStringLiteral("长度应为 8 字节")));

    QByteArray c0 = QByteArray::fromHex("010300000000");
    appendCrc(c0);
    i = analyzeModbusRequest(c0);
    QVERIFY(!i.valid);
    QVERIFY(i.error.contains(QStringLiteral("数量超出")));

    QByteArray c126 = QByteArray::fromHex("01030000007E");
    appendCrc(c126);
    i = analyzeModbusRequest(c126);
    QVERIFY(!i.valid);
    QVERIFY(i.error.contains(QStringLiteral("数量超出")));

    QByteArray badFc = QByteArray::fromHex("012B00000001");
    appendCrc(badFc);
    i = analyzeModbusRequest(badFc);
    QVERIFY(!i.valid);
    QVERIFY(i.error.contains(QStringLiteral("不支持的功能码")));

    QByteArray b10 = QByteArray::fromHex("01100000000203000100");
    appendCrc(b10);
    i = analyzeModbusRequest(b10);
    QVERIFY(!i.valid);
    QVERIFY(i.error.contains(QStringLiteral("字节计数不符")));
}

void TestProtocol::appendCrcBehavior()
{
    QByteArray out;
    QString err;

    // 6 字节数据 → 末尾追加 2 字节 CRC
    QVERIFY2(appendModbusCrc(QByteArray::fromHex("01050000FF00"), &out, &err), qPrintable(err));
    QCOMPARE(out, QByteArray::fromHex("01050000FF008C3A"));

    // 纯数据 DO1 断开
    QVERIFY2(appendModbusCrc(QByteArray::fromHex("010500000000"), &out, &err), qPrintable(err));
    QCOMPARE(out, QByteArray::fromHex("010500000000CDCA"));

    // 不判断长度/功能码：任意长度都只在末尾追加 2 字节
    const QByteArray shortData = QByteArray::fromHex("0105");
    QVERIFY2(appendModbusCrc(shortData, &out, &err), qPrintable(err));
    QCOMPARE(out.size(), shortData.size() + 2);
    QCOMPARE(out.left(shortData.size()), shortData);
    QVERIFY(crcValid(out));

    // 0x10 数据部分（11 字节）→ 追加后为 13 字节合法完整帧
    const QByteArray p10 = QByteArray::fromHex("0110000000020400010002");
    QVERIFY2(appendModbusCrc(p10, &out, &err), qPrintable(err));
    QCOMPARE(out.size(), p10.size() + 2);
    QVERIFY(crcValid(out));
    QVERIFY(analyzeModbusRequest(out).valid);

    // 已含 CRC 的完整帧再点一次 → 再追加 2 字节（纯追加语义，不做去重/替换）
    const QByteArray full8 = QByteArray::fromHex("01050000FF008C3A");
    QVERIFY2(appendModbusCrc(full8, &out, &err), qPrintable(err));
    QCOMPARE(out.size(), full8.size() + 2);
    QCOMPARE(out.left(full8.size()), full8);

    // 空输入报错
    QVERIFY(!appendModbusCrc(QByteArray(), &out, &err));
    QVERIFY(err.contains(QStringLiteral("为空")));
}

void TestProtocol::float32Parsing()
{
    // 现场数据 17244 1259 = 0x435C 0x04EB → 220.0192（高字在前 ABCD）
    const float v = registersToFloat32(0x435C, 0x04EB);
    QVERIFY(std::fabs(v - 220.01921f) < 0.0001f);
    QCOMPARE(formatFloat32Value(v), QStringLiteral("220.0192"));
    QCOMPARE(registerFloatTexts({0x435C, 0x04EB}), QStringList{QStringLiteral("220.0192")});

    // 多组寄存器：每 2 个解析一个；末尾不足 2 个忽略
    QCOMPARE(registerFloatTexts({0x435C, 0x04EB, 0x0000, 0x0000}),
             (QStringList{QStringLiteral("220.0192"), QStringLiteral("0")}));
    QCOMPARE(registerFloatTexts({0x435C, 0x04EB, 0x1234}),
             QStringList{QStringLiteral("220.0192")});
    QVERIFY(registerFloatTexts({0x1234}).isEmpty());

    // 非有限值显示 —
    QCOMPARE(formatFloat32Value(std::numeric_limits<float>::quiet_NaN()), QStringLiteral("—"));
    QCOMPARE(formatFloat32Value(std::numeric_limits<float>::infinity()), QStringLiteral("—"));
}

void TestProtocol::parseCustomResponses()
{
    // 0x03 读取：正常响应
    const QByteArray req03 = buildReadHolding(1, 0, 4);
    const ModbusRequestInfo info03 = analyzeModbusRequest(req03);
    QVERIFY(info03.valid);
    const QByteArray resp03 = makeResponse(1, 4, 0x08FD);
    QVector<quint16> regs;
    quint8 exc = 0xAA;
    QCOMPARE(parseResponseForRequest(resp03, req03, info03, &regs, &exc), FrameResult::Ok);
    QCOMPARE(regs.size(), 4);
    QCOMPARE(regs.at(0), quint16(0x08FD));
    QCOMPARE(exc, quint8(0));

    // 异常响应
    const QByteArray excResp = makeException(1, 0x02);
    QCOMPARE(expectedResponseLengthFor(QByteArray::fromHex("0183"), info03), 5);
    QCOMPARE(expectedResponseLengthFor(QByteArray::fromHex("0103"), info03), 13);
    QCOMPARE(parseResponseForRequest(excResp, req03, info03, &regs, &exc), FrameResult::ExceptionCode);
    QCOMPARE(exc, quint8(0x02));
    QVERIFY(regs.isEmpty());

    // CRC 错
    QByteArray badCrc = makeResponse(1, 4, 0x08FD);
    badCrc[badCrc.size() - 1] = static_cast<char>(static_cast<quint8>(badCrc.at(badCrc.size() - 1)) ^ 0x01);
    QCOMPARE(parseResponseForRequest(badCrc, req03, info03, nullptr, nullptr), FrameResult::CrcError);

    // 0x04 读取
    QByteArray req04 = QByteArray::fromHex("010400100002");
    appendCrc(req04);
    const ModbusRequestInfo info04 = analyzeModbusRequest(req04);
    QVERIFY(info04.valid);
    QByteArray resp04 = QByteArray::fromHex("01040412345678");
    appendCrc(resp04);
    regs.clear();
    QCOMPARE(parseResponseForRequest(resp04, req04, info04, &regs, nullptr), FrameResult::Ok);
    QCOMPARE(regs.size(), 2);
    QCOMPARE(regs.at(0), quint16(0x1234));
    QCOMPARE(regs.at(1), quint16(0x5678));

    // 0x06 写单寄存器：回显一致才通过
    QByteArray req06 = QByteArray::fromHex("010600011234");
    appendCrc(req06);
    const ModbusRequestInfo info06 = analyzeModbusRequest(req06);
    QVERIFY(info06.valid);
    QCOMPARE(parseResponseForRequest(req06, req06, info06, nullptr, nullptr), FrameResult::Ok);
    QByteArray diff06 = req06;
    diff06[5] = static_cast<char>(0x35);
    diff06.chop(2);
    appendCrc(diff06);
    QCOMPARE(parseResponseForRequest(diff06, req06, info06, nullptr, nullptr), FrameResult::FrameError);

    // 0x10 写多寄存器：响应只含 addr/fc/start/qty + CRC
    QByteArray req10 = QByteArray::fromHex("0110000000020400010002");
    appendCrc(req10);
    const ModbusRequestInfo info10 = analyzeModbusRequest(req10);
    QVERIFY(info10.valid);
    QByteArray resp10 = QByteArray::fromHex("011000000002");
    appendCrc(resp10);
    QCOMPARE(parseResponseForRequest(resp10, req10, info10, nullptr, nullptr), FrameResult::Ok);
    QByteArray resp10bad = QByteArray::fromHex("011000000003");
    appendCrc(resp10bad);
    QCOMPARE(parseResponseForRequest(resp10bad, req10, info10, nullptr, nullptr), FrameResult::FrameError);

    // 0x01 读线圈：响应长度按 ceil(qty/8)
    QByteArray req01 = QByteArray::fromHex("010100000010");
    appendCrc(req01);
    const ModbusRequestInfo info01 = analyzeModbusRequest(req01);
    QVERIFY(info01.valid);
    QByteArray resp01 = QByteArray::fromHex("010102A55A");
    appendCrc(resp01);
    QCOMPARE(parseResponseForRequest(resp01, req01, info01, nullptr, nullptr), FrameResult::Ok);
}

QTEST_GUILESS_MAIN(TestProtocol)
#include "test_protocol.moc"
