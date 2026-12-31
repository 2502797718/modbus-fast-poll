#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QtTest>

#include <cmath>

namespace {

struct CliResult {
    int exitCode = -1;
    QByteArray out;
    QByteArray err;
    QJsonObject json;
};

QString cliExePath()
{
    const QString env = qEnvironmentVariable("MODBUS_CLI_EXE");
    if (!env.isEmpty())
        return env;
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("modbus_cli.exe"));
}

CliResult runCli(const QStringList& args)
{
    CliResult r;
    QProcess p;
    p.start(cliExePath(), args);
    if (!p.waitForStarted(10000)) {
        r.err = "failed to start: " + p.errorString().toUtf8();
        return r;
    }
    if (!p.waitForFinished(30000)) {
        p.kill();
        p.waitForFinished(3000);
        r.err = "timeout";
        return r;
    }
    r.exitCode = p.exitCode();
    r.out = p.readAllStandardOutput();
    r.err = p.readAllStandardError();
    const QJsonDocument doc = QJsonDocument::fromJson(r.out);
    if (doc.isObject())
        r.json = doc.object();
    return r;
}

} // namespace

class TestCli : public QObject {
    Q_OBJECT
private slots:
    void crcAppendsTwoBytes();
    void validateRequestAndResponse();
    void validateBadRequestAndResponse();
    void pollArgumentErrors();
    void portsAndFtdiSmoke();
};

void TestCli::crcAppendsTwoBytes()
{
    const CliResult r = runCli({QStringLiteral("crc"), QStringLiteral("--hex"), QStringLiteral("01 05 00 00 FF 00")});
    QVERIFY2(r.exitCode == 0, r.out.constData());
    QVERIFY2(r.json.value(QStringLiteral("ok")).toBool(), r.out.constData());
    QCOMPARE(r.json.value(QStringLiteral("output_hex")).toString(),
             QStringLiteral("01 05 00 00 FF 00 8C 3A"));

    // 纯追加：已含 CRC 的 8 字节帧再追加 2 字节
    const CliResult r2 = runCli({QStringLiteral("crc"), QStringLiteral("--hex"),
                                 QStringLiteral("01 05 00 00 FF 00 8C 3A")});
    QVERIFY(r2.exitCode == 0);
    const QString outHex = r2.json.value(QStringLiteral("output_hex")).toString();
    const QStringList parts = outHex.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QCOMPARE(parts.size(), 10);
    QCOMPARE(parts.mid(0, 8).join(QLatin1Char(' ')), QStringLiteral("01 05 00 00 FF 00 8C 3A"));
}

void TestCli::validateRequestAndResponse()
{
    // 6 字节数据 + --append-crc → 合法 DO1 闭合帧
    const CliResult r = runCli({QStringLiteral("validate"), QStringLiteral("--request"),
                                QStringLiteral("01 05 00 00 FF 00"), QStringLiteral("--append-crc")});
    QVERIFY2(r.exitCode == 0, r.out.constData());
    QVERIFY(r.json.value(QStringLiteral("ok")).toBool());
    QVERIFY(r.json.value(QStringLiteral("valid")).toBool());
    QCOMPARE(r.json.value(QStringLiteral("request_hex")).toString(),
             QStringLiteral("01 05 00 00 FF 00 8C 3A"));
    QCOMPARE(r.json.value(QStringLiteral("function")).toInt(), 5);
    QCOMPARE(r.json.value(QStringLiteral("expected_response_bytes")).toInt(), 8);

    // 请求 + 响应：读出 0x435C 0x04EB → 浮点 220.0192
    const CliResult rr = runCli({
        QStringLiteral("validate"),
        QStringLiteral("--request"), QStringLiteral("01 03 00 00 00 02 C4 0B"),
        QStringLiteral("--response"), QStringLiteral("01 03 04 43 5C 04 EB 6D 2A")
    });
    QVERIFY2(rr.exitCode == 0, rr.out.constData());
    QVERIFY(rr.json.value(QStringLiteral("ok")).toBool());
    const QJsonObject resp = rr.json.value(QStringLiteral("response")).toObject();
    QCOMPARE(resp.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));
    const QJsonArray regs = resp.value(QStringLiteral("regs")).toArray();
    QCOMPARE(regs.size(), 2);
    QCOMPARE(regs.at(0).toInt(), 17244);
    QCOMPARE(regs.at(1).toInt(), 1259);
    const QJsonArray floats = resp.value(QStringLiteral("floats")).toArray();
    QCOMPARE(floats.size(), 1);
    QVERIFY(std::fabs(floats.at(0).toDouble() - 220.0192) < 0.0001);
}

void TestCli::validateBadRequestAndResponse()
{
    // CRC 错 → 退出码 4，仍输出结构化 JSON
    const CliResult badReq = runCli({QStringLiteral("validate"), QStringLiteral("--request"),
                                     QStringLiteral("01 05 00 00 FF 00 00 00")});
    QCOMPARE(badReq.exitCode, 4);
    QVERIFY(!badReq.json.value(QStringLiteral("ok")).toBool());
    QVERIFY(!badReq.json.value(QStringLiteral("valid")).toBool());
    QVERIFY(!badReq.json.value(QStringLiteral("error")).toString().isEmpty());

    // 响应 CRC 错 → 退出码 4
    const CliResult badResp = runCli({
        QStringLiteral("validate"),
        QStringLiteral("--request"), QStringLiteral("01 03 00 00 00 02 C4 0B"),
        QStringLiteral("--response"), QStringLiteral("01 03 04 43 5C 04 EB 6D 2B")
    });
    QCOMPARE(badResp.exitCode, 4);
    QVERIFY(!badResp.json.value(QStringLiteral("ok")).toBool());
    QCOMPARE(badResp.json.value(QStringLiteral("response")).toObject().value(QStringLiteral("result")).toString(),
             QStringLiteral("crc_error"));
}

void TestCli::pollArgumentErrors()
{
    const CliResult noPort = runCli({QStringLiteral("poll"), QStringLiteral("--seg"),
                                     QStringLiteral("1,0x2000,2"), QStringLiteral("--duration"),
                                     QStringLiteral("0.1")});
    QCOMPARE(noPort.exitCode, 2);
    QVERIFY(noPort.json.value(QStringLiteral("error")).toString().contains(QStringLiteral("--port")));

    const CliResult badSeg = runCli({QStringLiteral("poll"), QStringLiteral("--port"),
                                     QStringLiteral("COM250"), QStringLiteral("--seg"),
                                     QStringLiteral("0,0x2000,2")});
    QCOMPARE(badSeg.exitCode, 2);
    QVERIFY(badSeg.json.value(QStringLiteral("error")).toString().contains(QStringLiteral("从站地址")));

    const CliResult badInsert = runCli({QStringLiteral("poll"), QStringLiteral("--port"),
                                        QStringLiteral("COM250"), QStringLiteral("--seg"),
                                        QStringLiteral("1,0x2000,2"), QStringLiteral("--insert"),
                                        QStringLiteral("1:01050000FF000000")});
    QCOMPARE(badInsert.exitCode, 2);
}

void TestCli::portsAndFtdiSmoke()
{
    const CliResult ports = runCli({QStringLiteral("ports")});
    QVERIFY2(ports.exitCode == 0, ports.out.constData());
    QVERIFY(ports.json.value(QStringLiteral("ok")).toBool());
    QVERIFY(ports.json.value(QStringLiteral("ports")).isArray());

    const CliResult ftdi = runCli({QStringLiteral("ftdi")});
    QCOMPARE(ftdi.exitCode, 2);
    QVERIFY(ftdi.json.value(QStringLiteral("error")).toString().contains(QStringLiteral("--port")));
}

QTEST_MAIN(TestCli)
#include "test_cli.moc"
