#include "engine/PollEngine.h"
#include "export/CsvExporter.h"
#include "io/FtdiLatency.h"
#include "protocol/ModbusRtu.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSerialPortInfo>
#include <QSet>
#include <QStringList>
#include <QTimer>

#include <cmath>
#include <cstdio>

namespace {

constexpr int kExitOk = 0;
constexpr int kExitUsage = 2;
constexpr int kExitRuntime = 3;
constexpr int kExitValidation = 4;

struct ParsedArgs {
    QHash<QString, QStringList> values;
    QSet<QString> flags;
    QString error;

    bool has(const QString& key) const { return flags.contains(key) || values.contains(key); }
    QString single(const QString& key, const QString& def = QString()) const
    {
        const QStringList v = values.value(key);
        return v.isEmpty() ? def : v.first();
    }
};

ParsedArgs parseArgs(const QStringList& tokens)
{
    ParsedArgs out;
    static const QSet<QString> boolFlags = {
        QStringLiteral("include-records"), QStringLiteral("append-crc"),
        QStringLiteral("help"), QStringLiteral("h")
    };
    for (int i = 0; i < tokens.size(); ++i) {
        const QString t = tokens.at(i);
        if (t == QLatin1String("-h")) {
            out.flags.insert(QStringLiteral("help"));
            continue;
        }
        if (!t.startsWith(QLatin1String("--"))) {
            out.error = QStringLiteral("无法识别的参数：%1").arg(t);
            return out;
        }
        QString name = t.mid(2);
        QString value;
        bool hasInlineValue = false;
        const int eq = name.indexOf(QLatin1Char('='));
        if (eq >= 0) {
            value = name.mid(eq + 1);
            name = name.left(eq);
            hasInlineValue = true;
        }
        if (name.isEmpty()) {
            out.error = QStringLiteral("无效选项：%1").arg(t);
            return out;
        }
        if (boolFlags.contains(name)) {
            if (hasInlineValue) {
                out.error = QStringLiteral("选项 --%1 不接受值").arg(name);
                return out;
            }
            out.flags.insert(name);
            continue;
        }
        if (!hasInlineValue) {
            if (i + 1 >= tokens.size() || tokens.at(i + 1).startsWith(QLatin1String("--"))) {
                out.error = QStringLiteral("选项 --%1 缺少值").arg(name);
                return out;
            }
            value = tokens.at(++i);
        }
        out.values[name].append(value);
    }
    return out;
}

QString resultKey(FrameResult r)
{
    switch (r) {
    case FrameResult::Ok: return QStringLiteral("ok");
    case FrameResult::Timeout: return QStringLiteral("timeout");
    case FrameResult::CrcError: return QStringLiteral("crc_error");
    case FrameResult::ExceptionCode: return QStringLiteral("exception");
    case FrameResult::FrameError: return QStringLiteral("frame_error");
    }
    return QStringLiteral("unknown");
}

QString parityKey(Parity p)
{
    switch (p) {
    case Parity::None: return QStringLiteral("none");
    case Parity::Even: return QStringLiteral("even");
    case Parity::Odd: return QStringLiteral("odd");
    }
    return QStringLiteral("none");
}

QString stopBitsKey(StopBits s)
{
    return s == StopBits::Two ? QStringLiteral("2") : QStringLiteral("1");
}

QJsonArray floatsJson(const QVector<quint16>& regs)
{
    QJsonArray arr;
    const QStringList texts = registerFloatTexts(regs);
    for (const QString& t : texts) {
        if (t == QStringLiteral("—"))
            arr.append(QJsonValue());
        else
            arr.append(QJsonValue(t.toDouble()));
    }
    return arr;
}

QJsonObject statJson(const MetricStat& st)
{
    QJsonObject o;
    o.insert(QStringLiteral("n"), double(st.n));
    o.insert(QStringLiteral("min_ms"), st.min);
    o.insert(QStringLiteral("avg_ms"), st.avg);
    o.insert(QStringLiteral("max_ms"), st.max);
    o.insert(QStringLiteral("p95_ms"), st.p95);
    o.insert(QStringLiteral("p99_ms"), st.p99);
    return o;
}

QJsonObject countsJson(const SegmentSnapshot& s)
{
    const quint64 frames = s.ok + s.timeout + s.crc + s.exception + s.frameErr;
    QJsonObject o;
    o.insert(QStringLiteral("frames"), double(frames));
    o.insert(QStringLiteral("ok"), double(s.ok));
    o.insert(QStringLiteral("timeout"), double(s.timeout));
    o.insert(QStringLiteral("crc_error"), double(s.crc));
    o.insert(QStringLiteral("exception"), double(s.exception));
    o.insert(QStringLiteral("frame_error"), double(s.frameErr));
    o.insert(QStringLiteral("suspicious"), double(s.suspicious));
    o.insert(QStringLiteral("success_rate_pct"),
             frames > 0 ? double(s.ok) * 100.0 / double(frames) : 0.0);
    return o;
}

QJsonObject timingJson(const SegmentSnapshot& s)
{
    QJsonObject o;
    o.insert(QStringLiteral("send"), statJson(s.send));
    o.insert(QStringLiteral("slave_delay"), statJson(s.slaveDelay));
    o.insert(QStringLiteral("response"), statJson(s.response));
    o.insert(QStringLiteral("e2e"), statJson(s.e2e));
    return o;
}

QJsonObject segmentJson(int index, const SegmentConfig& sc, const SegmentSnapshot& s)
{
    QJsonObject o;
    o.insert(QStringLiteral("index"), index);
    o.insert(QStringLiteral("enabled"), sc.enabled);
    o.insert(QStringLiteral("slave"), int(sc.slaveAddr));
    o.insert(QStringLiteral("start_reg"), int(sc.startReg));
    o.insert(QStringLiteral("start_reg_hex"), QString::asprintf("0x%04X", int(sc.startReg)));
    o.insert(QStringLiteral("count"), int(sc.regCount));
    o.insert(QStringLiteral("counts"), countsJson(s));
    o.insert(QStringLiteral("timing_ms"), timingJson(s));
    o.insert(QStringLiteral("has_data"), s.hasData);
    o.insert(QStringLiteral("last_result"),
             s.hasData ? resultKey(s.lastResult) : QStringLiteral("none"));
    o.insert(QStringLiteral("last_response_ms"), s.hasData ? s.lastResponseMs : -1.0);
    o.insert(QStringLiteral("last_ok_wall_ms"), double(s.lastOkWallMs));
    o.insert(QStringLiteral("last_frame_wall_ms"), double(s.lastFrameWallMs));
    QJsonArray regsArray;
    for (quint16 v : s.lastRegs)
        regsArray.append(int(v));
    o.insert(QStringLiteral("last_regs"), regsArray);
    o.insert(QStringLiteral("last_floats"), floatsJson(s.lastRegs));
    o.insert(QStringLiteral("last_exception_code"), int(s.lastExceptionCode));
    return o;
}

QJsonObject insertedJson(const InsertSnapshot& s)
{
    QJsonObject o;
    SegmentSnapshot tmp;
    tmp.ok = s.ok;
    tmp.timeout = s.timeout;
    tmp.crc = s.crc;
    tmp.exception = s.exception;
    tmp.frameErr = s.frameErr;
    tmp.suspicious = s.suspicious;
    tmp.lastExceptionCode = s.lastExceptionCode;
    o.insert(QStringLiteral("counts"), countsJson(tmp));
    o.insert(QStringLiteral("timing_ms"), timingJson(tmp));
    o.insert(QStringLiteral("has_data"), s.hasData);
    o.insert(QStringLiteral("last_result"),
             s.hasData ? resultKey(s.lastResult) : QStringLiteral("none"));
    o.insert(QStringLiteral("last_response_ms"), s.hasData ? s.lastResponseMs : -1.0);
    o.insert(QStringLiteral("last_insert_index"), s.hasData ? int(s.lastInsertIndex) + 1 : 0);
    o.insert(QStringLiteral("last_trigger_frame"), double(s.lastTriggerFrame));
    o.insert(QStringLiteral("last_request_hex"), bytesToHexString(s.lastRequestRaw));
    o.insert(QStringLiteral("last_response_hex"), bytesToHexString(s.lastResponseRaw));
    o.insert(QStringLiteral("last_exception_code"), int(s.lastExceptionCode));
    return o;
}

QJsonObject cadenceJson(const CadenceSnapshot& c, int targetPeriodMs)
{
    QJsonObject o;
    o.insert(QStringLiteral("target_period_ms"), targetPeriodMs);
    o.insert(QStringLiteral("frames"), double(c.frames));
    o.insert(QStringLiteral("overrun"), double(c.overrun));
    o.insert(QStringLiteral("overrun_ratio_pct"),
             c.interval.n > 0 ? double(c.overrun) * 100.0 / double(c.interval.n) : 0.0);
    o.insert(QStringLiteral("interval"), statJson(c.interval));
    o.insert(QStringLiteral("duration"), statJson(c.duration));
    o.insert(QStringLiteral("last_interval_ms"), c.lastIntervalMs);
    return o;
}

QJsonObject recordJson(const FrameRecord& r, qint64 baseNs)
{
    auto relMs = [baseNs](qint64 ns) {
        if (ns < 0)
            return -1.0;
        return double(ns - baseNs) / 1000000.0;
    };
    QJsonObject o;
    o.insert(QStringLiteral("seq"), double(r.seq));
    o.insert(QStringLiteral("kind"),
             r.kind == FrameKind::Insert ? QStringLiteral("insert") : QStringLiteral("regular"));
    o.insert(QStringLiteral("type"),
             r.kind == FrameKind::Insert
                 ? QStringLiteral("insert#%1").arg(int(r.insertIndex) + 1)
                 : QStringLiteral("regular"));
    o.insert(QStringLiteral("insert_index"), r.kind == FrameKind::Insert ? int(r.insertIndex) + 1 : 0);
    o.insert(QStringLiteral("trigger_frame"), double(r.triggerFrame));
    o.insert(QStringLiteral("round"), double(r.round));
    o.insert(QStringLiteral("segment"), r.kind == FrameKind::Insert ? 0 : int(r.segIndex) + 1);
    o.insert(QStringLiteral("slave"), int(r.slaveAddr));
    o.insert(QStringLiteral("start_reg"), int(r.startReg));
    o.insert(QStringLiteral("start_reg_hex"), QString::asprintf("0x%04X", int(r.startReg)));
    o.insert(QStringLiteral("count"), int(r.regCount));
    o.insert(QStringLiteral("wall_ms_at_t0"), double(r.wallMsAtT0));
    o.insert(QStringLiteral("t0_ms"), relMs(r.t0Ns));
    o.insert(QStringLiteral("t1_ms"), relMs(r.t1Ns));
    o.insert(QStringLiteral("t2_ms"), relMs(r.t2Ns));
    o.insert(QStringLiteral("t3_ms"), relMs(r.t3Ns));
    o.insert(QStringLiteral("frame_interval_ms"), r.frameIntervalMs);
    o.insert(QStringLiteral("send_ms"), r.sendMs);
    o.insert(QStringLiteral("slave_delay_ms"), r.slaveDelayMs);
    o.insert(QStringLiteral("response_ms"), r.responseMs);
    o.insert(QStringLiteral("e2e_ms"), r.e2eMs);
    o.insert(QStringLiteral("result"), resultKey(r.result));
    o.insert(QStringLiteral("exception_code"), int(r.exceptionCode));
    o.insert(QStringLiteral("suspicious"), r.suspicious);
    QJsonArray regsArray;
    for (quint16 v : r.regs)
        regsArray.append(int(v));
    o.insert(QStringLiteral("regs"), regsArray);
    o.insert(QStringLiteral("floats"), floatsJson(r.regs));
    if (r.kind == FrameKind::Insert) {
        o.insert(QStringLiteral("request_hex"), bytesToHexString(r.requestRaw));
        o.insert(QStringLiteral("response_hex"), bytesToHexString(r.responseRaw));
    }
    return o;
}

bool emitJson(const QJsonObject& obj, const QString& outputPath, QString* err)
{
    QByteArray data = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (!data.endsWith('\n'))
        data.append('\n');
    if (!outputPath.isEmpty()) {
        const QFileInfo fi(outputPath);
        if (!fi.dir().exists()) {
            if (err)
                *err = QStringLiteral("输出目录不存在：") + fi.absolutePath();
            return false;
        }
        QFile f(outputPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (err)
                *err = QStringLiteral("无法写入 %1：%2").arg(outputPath, f.errorString());
            return false;
        }
        if (f.write(data) != data.size() || !f.flush()) {
            if (err)
                *err = QStringLiteral("写入 %1 失败：%2").arg(outputPath, f.errorString());
            return false;
        }
        f.close();
    }
    std::fwrite(data.constData(), 1, size_t(data.size()), stdout);
    std::fflush(stdout);
    return true;
}

int emitError(const QString& command, const QString& message, int exitCode,
              const QString& outputPath = QString())
{
    QJsonObject o;
    o.insert(QStringLiteral("ok"), false);
    o.insert(QStringLiteral("command"), command);
    o.insert(QStringLiteral("error"), message);
    o.insert(QStringLiteral("exit_code"), exitCode);
    emitJson(o, outputPath, nullptr);
    return exitCode;
}

bool checkAllowed(const ParsedArgs& a, const QSet<QString>& allowed, QString* err)
{
    for (auto it = a.values.constBegin(); it != a.values.constEnd(); ++it) {
        if (!allowed.contains(it.key())) {
            *err = QStringLiteral("未知选项：--%1").arg(it.key());
            return false;
        }
    }
    for (const QString& f : a.flags) {
        if (f == QLatin1String("help") || f == QLatin1String("h"))
            continue;
        if (!allowed.contains(f)) {
            *err = QStringLiteral("未知选项：--%1").arg(f);
            return false;
        }
    }
    return true;
}

bool parseParity(const QString& text, Parity* out)
{
    const QString s = text.trimmed().toLower();
    if (s == QLatin1String("none") || s == QLatin1String("n") || s == QLatin1String("无")) {
        *out = Parity::None;
        return true;
    }
    if (s == QLatin1String("even") || s == QLatin1String("e") || s == QLatin1String("偶")) {
        *out = Parity::Even;
        return true;
    }
    if (s == QLatin1String("odd") || s == QLatin1String("o") || s == QLatin1String("奇")) {
        *out = Parity::Odd;
        return true;
    }
    return false;
}

bool parseSegment(const QString& text, quint8* slave, quint16* startReg, quint16* count, QString* err)
{
    const QStringList parts = text.split(QLatin1Char(','), Qt::KeepEmptyParts);
    if (parts.size() != 3) {
        *err = QStringLiteral("--seg 格式应为 <从站地址>,<起始寄存器>,<寄存器数量>，例如 1,0x2000,2");
        return false;
    }
    bool ok1 = false, ok2 = false, ok3 = false;
    const uint slaveVal = parts.at(0).trimmed().toUInt(&ok1, 10);
    const QString startText = parts.at(1).trimmed();
    uint startVal = 0;
    if (startText.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
        startVal = startText.mid(2).toUInt(&ok2, 16);
    else
        startVal = startText.toUInt(&ok2, 10);
    const uint countVal = parts.at(2).trimmed().toUInt(&ok3, 10);
    if (!ok1 || !ok2 || !ok3) {
        *err = QStringLiteral("--seg 中存在无法解析的数字：%1").arg(text);
        return false;
    }
    if (slaveVal < 1 || slaveVal > 247) {
        *err = QStringLiteral("从站地址必须在 1~247 之间：%1").arg(slaveVal);
        return false;
    }
    if (startVal > 65535u) {
        *err = QStringLiteral("起始寄存器必须在 0~65535 之间：%1").arg(startText);
        return false;
    }
    if (countVal < 1 || countVal > uint(kMaxRegCount)) {
        *err = QStringLiteral("寄存器数量必须在 1~%1 之间：%2").arg(kMaxRegCount).arg(countVal);
        return false;
    }
    *slave = quint8(slaveVal);
    *startReg = quint16(startVal);
    *count = quint16(countVal);
    return true;
}

void printHelp()
{
    const char* help = R"HELP(Modbus 高速抄表上位机 CLI（modbus_cli）— 供脚本 / AI 调用

用法:
  modbus_cli.exe <command> [options]

命令:
  ports
      列出系统串口（含描述、VID/PID、FTDI LatencyTimer 信息），输出 JSON 数组。
  crc --hex <HEX>
      按输入的全部字节计算 Modbus CRC16 并在末尾追加 2 字节。
  validate --request <HEX> [--append-crc] [--response <HEX>]
      校验 Modbus RTU 请求帧；--append-crc 先追加 CRC；--response 按请求校验响应帧。
  ftdi --port <COMx> [--set-ms <1..255>]
      查询 FTDI 串口 LatencyTimer；带 --set-ms 时尝试修改（需要管理员权限）。
  poll [options]
      无界面执行轮询并输出 JSON 统计结果。
  help
      显示本帮助。

poll 选项:
  --port <COMx>               串口名，必填（如 COM7）
  --baud <n>                  波特率，默认 115200
  --parity none|even|odd      校验位，默认 none
  --stopbits 1|2              停止位，默认 1
  --period <ms>               目标周期（单帧间隔），默认 20，范围 1~60000
  --timeout <ms>              响应超时（单帧），默认 100，范围 1~5000
  --seg <slave>,<start>,<count>
                              采集段，最多 2 个（可重复）；start 支持十进制或 0x 十六进制
  --insert <frame>:<HEX>      插入规则，最多 4 条（可重复）：第 frame 个常规帧后插入该报文
  --duration <seconds>        轮询时长（秒），默认 5；与 --frames 二选一
  --frames <n>                收到 n 个常规帧后停止（与 --duration 二选一）
  --csv <detail.csv>          停止后导出帧明细 CSV 与同名 _summary.csv
  --include-records           在 JSON 中包含逐帧记录数组
  --output <result.json>      同时把 JSON 结果写入文件（UTF-8）

通用:
  --help, -h                  显示帮助

输出与退出码:
  所有业务命令向 stdout 输出 UTF-8 JSON（{ok, command, ...}）。
  退出码: 0 成功；2 参数/配置错误；3 运行期错误（串口打开/读写/导出失败）；
         4 报文校验不通过（validate）。

示例:
  modbus_cli.exe ports
  modbus_cli.exe crc --hex "01 05 00 00 FF 00"
  modbus_cli.exe validate --request "01 05 00 00 FF 00" --append-crc
  modbus_cli.exe validate --request "01 03 00 00 00 02 C4 0B" --response "01 03 04 43 5C 04 EB 6D 2A"
  modbus_cli.exe poll --port COM7 --baud 38400 --period 50 --timeout 100 ^
      --seg 1,0x2000,2 --duration 3 --csv out.csv --output result.json
  modbus_cli.exe poll --port COM7 --seg 1,0x2000,2 --frames 10 --include-records
  modbus_cli.exe poll --port COM7 --seg 1,0x2000,2 --insert "1:01050000FF008C3A" --duration 2

说明:
  - 浮点值按每 2 个寄存器、32 位 IEEE754、高字在前（ABCD）解析；
  - poll 只要命令正常完成即退出码 0，帧级超时/CRC 错等统计见 JSON counts；
  - 本工具不修改任何串口参数之外的系统设置；插入报文请确认从站与现场安全。
)HELP";
    std::fputs(help, stdout);
    std::fflush(stdout);
}

int cmdCrc(const ParsedArgs& a)
{
    QString err;
    const QString outputPath = a.single(QStringLiteral("output"));
    QSet<QString> allowed = {QStringLiteral("hex"), QStringLiteral("output")};
    if (!checkAllowed(a, allowed, &err))
        return emitError(QStringLiteral("crc"), err, kExitUsage, outputPath);
    const QString hexText = a.single(QStringLiteral("hex"));
    if (hexText.isEmpty())
        return emitError(QStringLiteral("crc"), QStringLiteral("缺少 --hex"), kExitUsage, outputPath);

    QByteArray bytes, result;
    if (!parseHexBytes(hexText, &bytes, &err))
        return emitError(QStringLiteral("crc"), err, kExitUsage, outputPath);
    if (!appendModbusCrc(bytes, &result, &err))
        return emitError(QStringLiteral("crc"), err, kExitUsage, outputPath);

    const QByteArray crcBytes = result.right(2);
    QJsonObject o;
    o.insert(QStringLiteral("ok"), true);
    o.insert(QStringLiteral("command"), QStringLiteral("crc"));
    o.insert(QStringLiteral("input_hex"), bytesToHexString(bytes));
    o.insert(QStringLiteral("appended_crc_hex"), bytesToHexString(crcBytes));
    o.insert(QStringLiteral("output_hex"), bytesToHexString(result));
    if (!emitJson(o, outputPath, &err))
        return emitError(QStringLiteral("crc"), err, kExitRuntime);
    return kExitOk;
}

int cmdValidate(const ParsedArgs& a)
{
    QString err;
    const QString outputPath = a.single(QStringLiteral("output"));
    QSet<QString> allowed = {QStringLiteral("request"), QStringLiteral("response"),
                             QStringLiteral("append-crc"), QStringLiteral("output")};
    if (!checkAllowed(a, allowed, &err))
        return emitError(QStringLiteral("validate"), err, kExitUsage, outputPath);
    const QString requestText = a.single(QStringLiteral("request"));
    if (requestText.isEmpty())
        return emitError(QStringLiteral("validate"), QStringLiteral("缺少 --request"), kExitUsage, outputPath);

    QByteArray request;
    if (!parseHexBytes(requestText, &request, &err))
        return emitError(QStringLiteral("validate"), err, kExitUsage, outputPath);
    if (a.flags.contains(QStringLiteral("append-crc"))) {
        QByteArray withCrc;
        if (!appendModbusCrc(request, &withCrc, &err))
            return emitError(QStringLiteral("validate"), err, kExitUsage, outputPath);
        request = withCrc;
    }

    const ModbusRequestInfo info = analyzeModbusRequest(request);
    QJsonObject o;
    o.insert(QStringLiteral("command"), QStringLiteral("validate"));
    o.insert(QStringLiteral("request_hex"), bytesToHexString(request));
    o.insert(QStringLiteral("valid"), info.valid);
    o.insert(QStringLiteral("summary"), info.summary);
    if (!info.valid) {
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"), info.error);
    } else {
        o.insert(QStringLiteral("slave_addr"), int(info.slaveAddr));
        o.insert(QStringLiteral("function"), int(info.function));
        o.insert(QStringLiteral("address"), int(info.address));
        o.insert(QStringLiteral("quantity"), int(info.quantity));
        o.insert(QStringLiteral("expected_response_bytes"), info.expectedNormalLength);
    }

    bool responseOk = true;
    if (info.valid && a.values.contains(QStringLiteral("response"))) {
        const QString respText = a.single(QStringLiteral("response"));
        QByteArray resp;
        QJsonObject ro;
        if (!parseHexBytes(respText, &resp, &err)) {
            ro.insert(QStringLiteral("valid"), false);
            ro.insert(QStringLiteral("error"), err);
            responseOk = false;
        } else {
            QVector<quint16> regs;
            quint8 exc = 0;
            const FrameResult result = parseResponseForRequest(resp, request, info, &regs, &exc);
            ro.insert(QStringLiteral("response_hex"), bytesToHexString(resp));
            ro.insert(QStringLiteral("result"), resultKey(result));
            ro.insert(QStringLiteral("ok"), result == FrameResult::Ok);
            if (result == FrameResult::ExceptionCode)
                ro.insert(QStringLiteral("exception_code"), int(exc));
            QJsonArray regsArray;
            for (quint16 v : regs)
                regsArray.append(int(v));
            ro.insert(QStringLiteral("regs"), regsArray);
            ro.insert(QStringLiteral("floats"), floatsJson(regs));
            if (result != FrameResult::Ok) {
                responseOk = false;
                QString reason;
                switch (result) {
                case FrameResult::Timeout: reason = QStringLiteral("响应超时"); break;
                case FrameResult::CrcError: reason = QStringLiteral("响应 CRC 校验失败"); break;
                case FrameResult::ExceptionCode:
                    reason = QStringLiteral("设备返回异常码 0x%1").arg(int(exc), 2, 16, QLatin1Char('0')).toUpper();
                    break;
                case FrameResult::FrameError: reason = QStringLiteral("响应帧结构/回显与请求不匹配"); break;
                default: break;
                }
                ro.insert(QStringLiteral("error"), reason);
            }
        }
        o.insert(QStringLiteral("response"), ro);
    }

    const bool allOk = info.valid && responseOk;
    if (info.valid) {
        o.insert(QStringLiteral("ok"), allOk);
        if (!allOk && !o.contains(QStringLiteral("error")))
            o.insert(QStringLiteral("error"), QStringLiteral("响应校验不通过"));
    }
    if (!emitJson(o, outputPath, &err))
        return emitError(QStringLiteral("validate"), err, kExitRuntime);
    return allOk ? kExitOk : kExitValidation;
}

int cmdPorts(const ParsedArgs& a)
{
    QString err;
    const QString outputPath = a.single(QStringLiteral("output"));
    QSet<QString> allowed = {QStringLiteral("output")};
    if (!checkAllowed(a, allowed, &err))
        return emitError(QStringLiteral("ports"), err, kExitUsage, outputPath);

    QJsonArray arr;
    const QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo& p : ports) {
        QJsonObject o;
        o.insert(QStringLiteral("port_name"), p.portName());
        o.insert(QStringLiteral("system_location"), p.systemLocation());
        o.insert(QStringLiteral("description"), p.description());
        o.insert(QStringLiteral("manufacturer"), p.manufacturer());
        if (p.hasVendorIdentifier())
            o.insert(QStringLiteral("vendor_id"), QString::asprintf("0x%04X", int(p.vendorIdentifier())));
        if (p.hasProductIdentifier())
            o.insert(QStringLiteral("product_id"), QString::asprintf("0x%04X", int(p.productIdentifier())));
        const FtdiLatency::Info f = FtdiLatency::query(p.portName());
        QJsonObject fo;
        fo.insert(QStringLiteral("found"), f.found);
        fo.insert(QStringLiteral("latency_ms"), f.latencyMs);
        fo.insert(QStringLiteral("instance_id"), f.instanceId);
        fo.insert(QStringLiteral("error"), f.error);
        o.insert(QStringLiteral("ftdi"), fo);
        arr.append(o);
    }
    QJsonObject o;
    o.insert(QStringLiteral("ok"), true);
    o.insert(QStringLiteral("command"), QStringLiteral("ports"));
    o.insert(QStringLiteral("ports"), arr);
    if (!emitJson(o, outputPath, &err))
        return emitError(QStringLiteral("ports"), err, kExitRuntime);
    return kExitOk;
}

int cmdFtdi(const ParsedArgs& a)
{
    QString err;
    const QString outputPath = a.single(QStringLiteral("output"));
    QSet<QString> allowed = {QStringLiteral("port"), QStringLiteral("set-ms"), QStringLiteral("output")};
    if (!checkAllowed(a, allowed, &err))
        return emitError(QStringLiteral("ftdi"), err, kExitUsage, outputPath);
    const QString port = a.single(QStringLiteral("port"));
    if (port.isEmpty())
        return emitError(QStringLiteral("ftdi"), QStringLiteral("缺少 --port"), kExitUsage, outputPath);

    QJsonObject o;
    o.insert(QStringLiteral("command"), QStringLiteral("ftdi"));
    o.insert(QStringLiteral("port"), port);
    if (a.values.contains(QStringLiteral("set-ms"))) {
        bool ok = false;
        const int ms = a.single(QStringLiteral("set-ms")).toInt(&ok);
        if (!ok || ms < 1 || ms > 255)
            return emitError(QStringLiteral("ftdi"), QStringLiteral("--set-ms 必须在 1~255 之间"), kExitUsage, outputPath);
        const int rc = FtdiLatency::helperMain(port, ms);
        o.insert(QStringLiteral("exit_code"), rc);
        o.insert(QStringLiteral("message"), FtdiLatency::exitCodeText(rc));
        o.insert(QStringLiteral("ok"), rc == 0);
        if (rc != 0)
            o.insert(QStringLiteral("error"), FtdiLatency::exitCodeText(rc));
    } else {
        const FtdiLatency::Info f = FtdiLatency::query(port);
        o.insert(QStringLiteral("ok"), f.found && f.error.isEmpty());
        o.insert(QStringLiteral("found"), f.found);
        o.insert(QStringLiteral("latency_ms"), f.latencyMs);
        o.insert(QStringLiteral("instance_id"), f.instanceId);
        o.insert(QStringLiteral("error"), f.error);
    }
    if (!emitJson(o, outputPath, &err))
        return emitError(QStringLiteral("ftdi"), err, kExitRuntime);
    return o.value(QStringLiteral("ok")).toBool() ? kExitOk : kExitRuntime;
}

int cmdPoll(const ParsedArgs& a)
{
    QString err;
    const QString outputPath = a.single(QStringLiteral("output"));
    const QString command = QStringLiteral("poll");
    QSet<QString> allowed = {
        QStringLiteral("port"), QStringLiteral("baud"), QStringLiteral("parity"),
        QStringLiteral("stopbits"), QStringLiteral("period"), QStringLiteral("timeout"),
        QStringLiteral("seg"), QStringLiteral("insert"), QStringLiteral("duration"),
        QStringLiteral("frames"), QStringLiteral("csv"), QStringLiteral("include-records"),
        QStringLiteral("output")
    };
    if (!checkAllowed(a, allowed, &err))
        return emitError(command, err, kExitUsage, outputPath);

    PollConfig cfg = defaultPollConfig();
    // CLI 默认不启用任何插入规则；必须显式通过 --insert 指定
    for (int i = 0; i < kMaxInsertRules; ++i) {
        cfg.insert[i].enabled = false;
        cfg.insert[i].triggerFrame = 1;
        cfg.insert[i].request.clear();
    }
    for (int i = 0; i < kMaxSegments; ++i) {
        cfg.seg[i].enabled = false;
    }

    cfg.serial.portName = a.single(QStringLiteral("port")).trimmed();
    if (cfg.serial.portName.isEmpty())
        return emitError(command, QStringLiteral("缺少 --port（例如 --port COM7）"), kExitUsage, outputPath);

    if (a.values.contains(QStringLiteral("baud"))) {
        bool ok = false;
        const int baud = a.single(QStringLiteral("baud")).toInt(&ok);
        if (!ok || baud < 300 || baud > 10000000)
            return emitError(command, QStringLiteral("--baud 非法"), kExitUsage, outputPath);
        cfg.serial.baudRate = baud;
    }
    if (a.values.contains(QStringLiteral("parity"))) {
        if (!parseParity(a.single(QStringLiteral("parity")), &cfg.serial.parity))
            return emitError(command, QStringLiteral("--parity 只能是 none/even/odd"), kExitUsage, outputPath);
    }
    if (a.values.contains(QStringLiteral("stopbits"))) {
        const QString s = a.single(QStringLiteral("stopbits")).trimmed();
        if (s == QLatin1String("1"))
            cfg.serial.stopBits = StopBits::One;
        else if (s == QLatin1String("2"))
            cfg.serial.stopBits = StopBits::Two;
        else
            return emitError(command, QStringLiteral("--stopbits 只能是 1 或 2"), kExitUsage, outputPath);
    }
    if (a.values.contains(QStringLiteral("period"))) {
        bool ok = false;
        const int v = a.single(QStringLiteral("period")).toInt(&ok);
        if (!ok || v < 1 || v > 60000)
            return emitError(command, QStringLiteral("--period 必须在 1~60000 ms 之间"), kExitUsage, outputPath);
        cfg.targetPeriodMs = v;
    }
    if (a.values.contains(QStringLiteral("timeout"))) {
        bool ok = false;
        const int v = a.single(QStringLiteral("timeout")).toInt(&ok);
        if (!ok || v < 1 || v > 5000)
            return emitError(command, QStringLiteral("--timeout 必须在 1~5000 ms 之间"), kExitUsage, outputPath);
        cfg.timeoutMs = v;
    }

    const QStringList segTexts = a.values.value(QStringLiteral("seg"));
    if (segTexts.isEmpty())
        return emitError(command, QStringLiteral("至少需要一个 --seg <slave>,<start>,<count>"), kExitUsage, outputPath);
    if (segTexts.size() > kMaxSegments)
        return emitError(command, QStringLiteral("--seg 最多 %1 个").arg(kMaxSegments), kExitUsage, outputPath);
    for (int i = 0; i < segTexts.size(); ++i) {
        quint8 slave = 0;
        quint16 start = 0, count = 0;
        if (!parseSegment(segTexts.at(i), &slave, &start, &count, &err))
            return emitError(command, err, kExitUsage, outputPath);
        cfg.seg[i].enabled = true;
        cfg.seg[i].slaveAddr = slave;
        cfg.seg[i].startReg = start;
        cfg.seg[i].regCount = count;
    }

    const QStringList insertTexts = a.values.value(QStringLiteral("insert"));
    if (insertTexts.size() > kMaxInsertRules)
        return emitError(command, QStringLiteral("--insert 最多 %1 条").arg(kMaxInsertRules), kExitUsage, outputPath);
    for (int i = 0; i < insertTexts.size(); ++i) {
        const QString text = insertTexts.at(i);
        const int colon = text.indexOf(QLatin1Char(':'));
        if (colon <= 0) {
            return emitError(command,
                             QStringLiteral("--insert 格式应为 <frame>:<HEX>，例如 1:01050000FF008C3A"),
                             kExitUsage, outputPath);
        }
        bool ok = false;
        const qulonglong frameNo = text.left(colon).trimmed().toULongLong(&ok);
        if (!ok || frameNo < 1)
            return emitError(command, QStringLiteral("--insert 的帧号必须是正整数"), kExitUsage, outputPath);
        QByteArray req;
        if (!parseHexBytes(text.mid(colon + 1), &req, &err))
            return emitError(command, QStringLiteral("--insert 报文解析失败：%1").arg(err), kExitUsage, outputPath);
        const ModbusRequestInfo info = analyzeModbusRequest(req);
        if (!info.valid) {
            return emitError(command,
                             QStringLiteral("--insert 第 %1 条报文校验失败：%2").arg(i + 1).arg(info.error),
                             kExitUsage, outputPath);
        }
        cfg.insert[i].enabled = true;
        cfg.insert[i].triggerFrame = quint64(frameNo);
        cfg.insert[i].request = req;
    }

    const bool hasDuration = a.values.contains(QStringLiteral("duration"));
    const bool hasFrames = a.values.contains(QStringLiteral("frames"));
    if (hasDuration && hasFrames)
        return emitError(command, QStringLiteral("--duration 与 --frames 不能同时指定"), kExitUsage, outputPath);
    double durationSec = 5.0;
    quint64 targetFrames = 0;
    if (hasDuration) {
        bool ok = false;
        durationSec = a.single(QStringLiteral("duration")).toDouble(&ok);
        if (!ok || durationSec <= 0.0 || durationSec > 86400.0)
            return emitError(command, QStringLiteral("--duration 必须是大于 0 的秒数（<=86400）"), kExitUsage, outputPath);
    }
    if (hasFrames) {
        bool ok = false;
        targetFrames = a.single(QStringLiteral("frames")).toULongLong(&ok);
        if (!ok || targetFrames < 1)
            return emitError(command, QStringLiteral("--frames 必须是正整数"), kExitUsage, outputPath);
    }

    const QString csvPath = a.single(QStringLiteral("csv"));
    const bool includeRecords = a.flags.contains(QStringLiteral("include-records"));

    PollEngine engine;
    bool portError = false;
    QString engineErr;
    QEventLoop loop;
    QObject::connect(&engine, &PollEngine::stopped, &loop,
                     [&](bool errPort, const QString& errMsg) {
                         portError = errPort;
                         engineErr = errMsg;
                         loop.quit();
                     });

    QTimer durationTimer;
    durationTimer.setSingleShot(true);
    if (!hasFrames) {
        const int ms = int(std::llround(durationSec * 1000.0));
        durationTimer.setInterval(qMax(1, ms));
        QObject::connect(&durationTimer, &QTimer::timeout, &engine, [&engine]() {
            engine.requestStop();
        });
    }

    QTimer frameTimer;
    frameTimer.setInterval(2);
    if (hasFrames) {
        QObject::connect(&frameTimer, &QTimer::timeout, &engine, [&]() {
            if (engine.snapshot().cadence.frames >= targetFrames) {
                frameTimer.stop();
                durationTimer.stop();
                engine.requestStop();
            }
        });
    }

    engine.start(cfg);
    if (!hasFrames)
        durationTimer.start();
    else
        frameTimer.start();
    loop.exec();
    durationTimer.stop();
    frameTimer.stop();
    engine.wait(5000);

    const Snapshot snap = engine.snapshot();
    if (portError) {
        QString msg = engineErr.isEmpty() ? QStringLiteral("串口运行失败") : engineErr;
        return emitError(command, msg, kExitRuntime, outputPath);
    }

    QJsonObject o;
    o.insert(QStringLiteral("ok"), true);
    o.insert(QStringLiteral("command"), command);
    o.insert(QStringLiteral("port_error"), false);

    QJsonObject co;
    co.insert(QStringLiteral("port"), cfg.serial.portName);
    co.insert(QStringLiteral("baud"), cfg.serial.baudRate);
    co.insert(QStringLiteral("parity"), parityKey(cfg.serial.parity));
    co.insert(QStringLiteral("stopbits"), stopBitsKey(cfg.serial.stopBits));
    co.insert(QStringLiteral("target_period_ms"), cfg.targetPeriodMs);
    co.insert(QStringLiteral("timeout_ms"), cfg.timeoutMs);
    QJsonArray segCfg;
    for (int i = 0; i < kMaxSegments; ++i) {
        if (!cfg.seg[i].enabled)
            continue;
        QJsonObject so;
        so.insert(QStringLiteral("segment"), i + 1);
        so.insert(QStringLiteral("slave"), int(cfg.seg[i].slaveAddr));
        so.insert(QStringLiteral("start_reg"), int(cfg.seg[i].startReg));
        so.insert(QStringLiteral("start_reg_hex"), QString::asprintf("0x%04X", int(cfg.seg[i].startReg)));
        so.insert(QStringLiteral("count"), int(cfg.seg[i].regCount));
        segCfg.append(so);
    }
    co.insert(QStringLiteral("segments"), segCfg);
    QJsonArray insCfg;
    for (int i = 0; i < kMaxInsertRules; ++i) {
        if (!cfg.insert[i].enabled)
            continue;
        QJsonObject io;
        io.insert(QStringLiteral("rule"), i + 1);
        io.insert(QStringLiteral("trigger_frame"), double(cfg.insert[i].triggerFrame));
        io.insert(QStringLiteral("request_hex"), bytesToHexString(cfg.insert[i].request));
        insCfg.append(io);
    }
    co.insert(QStringLiteral("insert_rules"), insCfg);
    o.insert(QStringLiteral("config"), co);

    QJsonObject s;
    s.insert(QStringLiteral("run_start_wall_ms"), double(snap.runStartWallMs));
    s.insert(QStringLiteral("run_elapsed_ms"), snap.runElapsedMs);
    s.insert(QStringLiteral("total_frames"), double(snap.frames));
    s.insert(QStringLiteral("regular_frames"), double(snap.cadence.frames));
    s.insert(QStringLiteral("records_captured"), double(snap.recordCount));
    s.insert(QStringLiteral("records_capacity"), double(snap.recordCapacity));
    s.insert(QStringLiteral("counts"), QJsonObject{
        {QStringLiteral("seg1"), countsJson(snap.seg[0])},
        {QStringLiteral("seg2"), countsJson(snap.seg[1])},
        {QStringLiteral("total"), countsJson(snap.total)},
    });
    s.insert(QStringLiteral("timing_ms"), QJsonObject{
        {QStringLiteral("seg1"), timingJson(snap.seg[0])},
        {QStringLiteral("seg2"), timingJson(snap.seg[1])},
    });
    s.insert(QStringLiteral("cadence"), cadenceJson(snap.cadence, cfg.targetPeriodMs));
    o.insert(QStringLiteral("summary"), s);

    QJsonArray segs;
    for (int i = 0; i < kMaxSegments; ++i) {
        if (!cfg.seg[i].enabled)
            continue;
        segs.append(segmentJson(i + 1, cfg.seg[i], snap.seg[i]));
    }
    o.insert(QStringLiteral("segments"), segs);
    o.insert(QStringLiteral("inserted"), insertedJson(snap.inserted));

    const QVector<FrameRecord> records = engine.takeRecords();
    if (!csvPath.isEmpty()) {
        const CsvExportResult csv = CsvExporter::exportAll(csvPath, records, snap);
        if (!csv.ok) {
            return emitError(command, csv.error, kExitRuntime, outputPath);
        }
        QJsonObject co2;
        co2.insert(QStringLiteral("detail"), QFileInfo(csv.detailPath).absoluteFilePath());
        co2.insert(QStringLiteral("summary"), QFileInfo(csv.summaryPath).absoluteFilePath());
        o.insert(QStringLiteral("csv"), co2);
    }
    if (includeRecords) {
        QJsonArray arr;
        for (const FrameRecord& r : records)
            arr.append(recordJson(r, snap.firstT0Ns));
        o.insert(QStringLiteral("records"), arr);
    }

    if (!emitJson(o, outputPath, &err))
        return emitError(command, err, kExitRuntime);
    return kExitOk;
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("modbus_cli"));
    app.setApplicationVersion(QStringLiteral("1.0.0"));

    QStringList args = app.arguments();
    args.removeFirst();
    if (args.isEmpty() || args.first() == QLatin1String("help") ||
        args.first() == QLatin1String("--help") || args.first() == QLatin1String("-h")) {
        printHelp();
        return kExitOk;
    }

    const QString command = args.takeFirst();
    const ParsedArgs parsed = parseArgs(args);
    if (!parsed.error.isEmpty())
        return emitError(command, parsed.error, kExitUsage);

    // 命令级 --help
    if (parsed.flags.contains(QStringLiteral("help")) || parsed.flags.contains(QStringLiteral("h"))) {
        printHelp();
        return kExitOk;
    }

    if (command == QLatin1String("crc"))
        return cmdCrc(parsed);
    if (command == QLatin1String("validate"))
        return cmdValidate(parsed);
    if (command == QLatin1String("ports"))
        return cmdPorts(parsed);
    if (command == QLatin1String("ftdi"))
        return cmdFtdi(parsed);
    if (command == QLatin1String("poll"))
        return cmdPoll(parsed);

    return emitError(command, QStringLiteral("未知命令：%1（可用：ports/crc/validate/ftdi/poll/help）").arg(command),
                     kExitUsage);
}
