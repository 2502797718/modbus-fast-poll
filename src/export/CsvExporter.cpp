#include "export/CsvExporter.h"

#include "protocol/ModbusRtu.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>

namespace {

const QString kCrlf = QStringLiteral("\r\n");

QString fmt3(double v)
{
    return QString::number(v, 'f', 3);
}

QString hex4(quint16 v)
{
    return QString::asprintf("0x%04X", v);
}

QString hex2(quint8 v)
{
    return QString::asprintf("0x%02X", v);
}

QString resultName(FrameResult r)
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

QString parityName(Parity p)
{
    switch (p) {
    case Parity::None: return QStringLiteral("无");
    case Parity::Even: return QStringLiteral("偶");
    case Parity::Odd: return QStringLiteral("奇");
    }
    return QString();
}

QString stopBitsName(StopBits s)
{
    return (s == StopBits::Two) ? QStringLiteral("2") : QStringLiteral("1");
}

QString localTime(qint64 wallMs)
{
    return QDateTime::fromMSecsSinceEpoch(wallMs).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
}

// 字段含逗号、引号或换行时按 CSV 规则加引号
QString escapeField(const QString& s)
{
    if (s.contains(QLatin1Char(',')) || s.contains(QLatin1Char('"')) ||
        s.contains(QLatin1Char('\n')) || s.contains(QLatin1Char('\r'))) {
        QString t = s;
        t.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + t + QLatin1Char('"');
    }
    return s;
}

QString row(const QStringList& fields)
{
    QStringList out;
    out.reserve(fields.size());
    for (const QString& f : fields)
        out << escapeField(f);
    return out.join(QLatin1Char(',')) + kCrlf;
}

bool writeTextFile(const QString& path, const QByteArray& body, QString* err)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (err)
            *err = QStringLiteral("无法写入 %1：%2").arg(path, f.errorString());
        return false;
    }
    static const char kBom[3] = {char(0xEF), char(0xBB), char(0xBF)};
    if (f.write(kBom, 3) != 3) {
        if (err)
            *err = QStringLiteral("写入 %1 失败：%2").arg(path, f.errorString());
        return false;
    }
    if (f.write(body) != body.size()) {
        if (err)
            *err = QStringLiteral("写入 %1 失败：%2").arg(path, f.errorString());
        return false;
    }
    f.close();
    if (f.error() != QFileDevice::NoError) {
        if (err)
            *err = QStringLiteral("写入 %1 失败：%2").arg(path, f.errorString());
        return false;
    }
    return true;
}

QString buildDetailBody(const QVector<FrameRecord>& records, const Snapshot& snap)
{
    QString out;
    out.reserve(records.size() * 160 + 256);

    const QStringList header = {
        QStringLiteral("序号"), QStringLiteral("轮次"), QStringLiteral("段"),
        QStringLiteral("从站地址"), QStringLiteral("起始寄存器"), QStringLiteral("寄存器数量"),
        QStringLiteral("本地时间(t0)"),
        QStringLiteral("t0相对(ms)"), QStringLiteral("t1(ms)"), QStringLiteral("t2(ms)"), QStringLiteral("t3(ms)"),
        QStringLiteral("发送耗时(ms)"), QStringLiteral("从站响应延时(ms)"),
        QStringLiteral("报文响应时长(ms)"), QStringLiteral("端到端往返(ms)"),
        QStringLiteral("帧间隔(ms)"), QStringLiteral("结果"), QStringLiteral("异常码"),
        QStringLiteral("可疑"), QStringLiteral("寄存器值"), QStringLiteral("浮点值"),
        QStringLiteral("类型"), QStringLiteral("请求报文(HEX)"), QStringLiteral("响应报文(HEX)")
    };
    out += row(header);

    const qint64 baseNs = snap.firstT0Ns;

    for (const FrameRecord& r : records) {
        auto relMs = [baseNs](qint64 ns) {
            return fmt3(double(ns - baseNs) / 1000000.0);
        };
        auto optMs = [](double v) {
            return v >= 0.0 ? fmt3(v) : QString();
        };

        const bool isInsert = (r.kind == FrameKind::Insert);
        QStringList f;
        f << QString::number(r.seq)
          << QString::number(r.round)
          << (isInsert ? QString() : QString::number(int(r.segIndex) + 1))
          << QString::number(int(r.slaveAddr))
          << (isInsert ? QString() : hex4(r.startReg))
          << (isInsert ? QString() : QString::number(int(r.regCount)))
          << localTime(r.wallMsAtT0)
          << relMs(r.t0Ns)
          << relMs(r.t1Ns)
          << (r.t2Ns >= 0 ? relMs(r.t2Ns) : QString())
          << relMs(r.t3Ns)
          << optMs(r.sendMs)
          << optMs(r.slaveDelayMs)
          << optMs(r.responseMs)
          << optMs(r.e2eMs)
          << optMs(r.frameIntervalMs)
          << resultName(r.result)
          << (r.result == FrameResult::ExceptionCode ? hex2(r.exceptionCode) : QString())
          << (r.suspicious ? QStringLiteral("1") : QStringLiteral("0"));

        QString regsText;
        if (r.result == FrameResult::Ok) {
            QStringList vals;
            vals.reserve(r.regs.size());
            for (quint16 v : r.regs)
                vals << QString::number(int(v));
            regsText = vals.join(QLatin1Char(' '));
        }
        f << regsText;
        // 每 2 个寄存器按 32 位浮点（高字在前）解析，多个结果空格分隔；不足 2 个则留空
        f << registerFloatTexts(r.regs).join(QLatin1Char(' '));
        f << (isInsert ? QStringLiteral("插入#%1").arg(int(r.insertIndex) + 1) : QStringLiteral("常规"));
        f << (isInsert ? bytesToHexString(r.requestRaw) : QString());
        f << (isInsert ? bytesToHexString(r.responseRaw) : QString());
        out += row(f);
    }
    return out;
}

QString segmentSummary(const SegmentConfig& sc)
{
    if (!sc.enabled)
        return QStringLiteral("未启用");
    return QStringLiteral("启用 从站=%1 起始寄存器=%2 数量=%3")
        .arg(int(sc.slaveAddr))
        .arg(hex4(sc.startReg))
        .arg(int(sc.regCount));
}

QString rateText(quint64 ok, quint64 frames)
{
    if (frames == 0)
        return QString();
    return fmt3(double(ok) * 100.0 / double(frames));
}

quint64 frameCountOf(const SegmentSnapshot& s)
{
    return s.ok + s.timeout + s.crc + s.exception + s.frameErr;
}

QStringList countRow(const QString& name, const SegmentSnapshot& s)
{
    QStringList f;
    f << name
      << QString::number(s.ok)
      << QString::number(s.timeout)
      << QString::number(s.crc)
      << QString::number(s.exception)
      << QString::number(s.frameErr)
      << QString::number(s.suspicious)
      << rateText(s.ok, frameCountOf(s));
    return f;
}

QStringList statRow(const QString& name, const MetricStat& st)
{
    QStringList f;
    f << name << QString::number(st.n);
    if (st.n == 0) {
        f << QString() << QString() << QString() << QString() << QString();
    } else {
        f << fmt3(st.min) << fmt3(st.avg) << fmt3(st.max) << fmt3(st.p95) << fmt3(st.p99);
    }
    return f;
}

QString buildSummaryBody(const Snapshot& snap)
{
    QString out;
    const PollConfig& c = snap.config;

    out += row({QStringLiteral("[运行]")});
    out += row({QStringLiteral("项目"), QStringLiteral("值")});
    out += row({QStringLiteral("运行开始本地时间"), snap.runStartWallMs > 0 ? localTime(snap.runStartWallMs) : QString()});
    out += row({QStringLiteral("串口"), c.serial.portName});
    out += row({QStringLiteral("波特率"), QString::number(c.serial.baudRate)});
    out += row({QStringLiteral("校验"), parityName(c.serial.parity)});
    out += row({QStringLiteral("停止位"), stopBitsName(c.serial.stopBits)});
    out += row({QStringLiteral("目标周期-单帧(ms)"), QString::number(c.targetPeriodMs)});
    out += row({QStringLiteral("响应超时-单帧(ms)"), QString::number(c.timeoutMs)});
    out += row({QStringLiteral("段1"), segmentSummary(c.seg[0])});
    out += row({QStringLiteral("段2"), segmentSummary(c.seg[1])});
    for (int i = 0; i < kMaxInsertRules; ++i) {
        const InsertRule& ir = c.insert[i];
        if (!ir.enabled)
            continue;
        out += row({QStringLiteral("插入规则%1").arg(i + 1),
                    QStringLiteral("启用 第%1个常规帧后 报文=%2")
                        .arg(ir.triggerFrame)
                        .arg(bytesToHexString(ir.request))});
    }
    out += row({QStringLiteral("总帧次"), QString::number(snap.cadence.frames)});
    out += row({QStringLiteral("插入包总数"), QString::number(snap.inserted.ok + snap.inserted.timeout +
                                                          snap.inserted.crc + snap.inserted.exception +
                                                          snap.inserted.frameErr)});
    out += row({QStringLiteral("超拍次数"), QString::number(snap.cadence.overrun)});
    const quint64 intervalN = snap.cadence.interval.n;
    out += row({QStringLiteral("超拍比例(%)"),
                intervalN > 0 ? fmt3(double(snap.cadence.overrun) * 100.0 / double(intervalN)) : QStringLiteral("0.000")});
    out += row({QStringLiteral("运行时长(ms)"), fmt3(snap.runElapsedMs)});
    out += kCrlf;

    out += row({QStringLiteral("[帧计数]")});
    out += row({QStringLiteral("范围"), QStringLiteral("成功"), QStringLiteral("超时"),
                QStringLiteral("CRC错"), QStringLiteral("异常码"), QStringLiteral("帧错"),
                QStringLiteral("可疑"), QStringLiteral("成功率(%)")});
    out += row(countRow(QStringLiteral("段1"), snap.seg[0]));
    out += row(countRow(QStringLiteral("段2"), snap.seg[1]));
    out += row(countRow(QStringLiteral("合计"), snap.total));
    out += kCrlf;

    out += row({QStringLiteral("[插入包]")});
    out += row({QStringLiteral("范围"), QStringLiteral("成功"), QStringLiteral("超时"),
                QStringLiteral("CRC错"), QStringLiteral("异常码"), QStringLiteral("帧错"),
                QStringLiteral("可疑"), QStringLiteral("成功率(%)")});
    {
        const InsertSnapshot& x = snap.inserted;
        const quint64 n = x.ok + x.timeout + x.crc + x.exception + x.frameErr;
        out += row({QStringLiteral("插入"), QString::number(x.ok), QString::number(x.timeout),
                    QString::number(x.crc), QString::number(x.exception), QString::number(x.frameErr),
                    QString::number(x.suspicious), rateText(x.ok, n)});
    }
    out += kCrlf;

    out += row({QStringLiteral("[耗时(ms)]")});
    out += row({QStringLiteral("指标"), QStringLiteral("样本数"), QStringLiteral("最小"),
                QStringLiteral("平均"), QStringLiteral("最大"), QStringLiteral("P95"), QStringLiteral("P99")});
    for (int i = 0; i < kMaxSegments; ++i) {
        const QString prefix = QStringLiteral("段%1·").arg(i + 1);
        const SegmentSnapshot& s = snap.seg[i];
        out += row(statRow(prefix + QStringLiteral("发送耗时"), s.send));
        out += row(statRow(prefix + QStringLiteral("从站响应延时"), s.slaveDelay));
        out += row(statRow(prefix + QStringLiteral("报文响应时长"), s.response));
        out += row(statRow(prefix + QStringLiteral("端到端往返"), s.e2e));
    }
    out += row(statRow(QStringLiteral("帧·实际间隔"), snap.cadence.interval));
    out += row(statRow(QStringLiteral("帧·单帧时长"), snap.cadence.duration));
    out += row(statRow(QStringLiteral("插入·发送耗时"), snap.inserted.send));
    out += row(statRow(QStringLiteral("插入·从站响应延时"), snap.inserted.slaveDelay));
    out += row(statRow(QStringLiteral("插入·报文响应时长"), snap.inserted.response));
    out += row(statRow(QStringLiteral("插入·端到端往返"), snap.inserted.e2e));

    return out;
}

} // namespace

QString CsvExporter::summaryPathFor(const QString& detailPath)
{
    QString base = detailPath;
    if (base.endsWith(QStringLiteral(".csv"), Qt::CaseInsensitive))
        base.chop(4);
    return base + QStringLiteral("_summary.csv");
}

CsvExportResult CsvExporter::exportAll(const QString& detailPath,
                                       const QVector<FrameRecord>& records,
                                       const Snapshot& snap)
{
    CsvExportResult res;
    res.detailPath = detailPath;
    res.summaryPath = summaryPathFor(detailPath);

    const QFileInfo fi(detailPath);
    if (!fi.dir().exists()) {
        res.error = QStringLiteral("导出目录不存在：") + fi.absolutePath();
        return res;
    }

    QString err;
    if (!writeTextFile(detailPath, buildDetailBody(records, snap).toUtf8(), &err)) {
        res.error = err;
        return res;
    }
    if (!writeTextFile(res.summaryPath, buildSummaryBody(snap).toUtf8(), &err)) {
        res.error = err;
        return res;
    }
    res.ok = true;
    return res;
}
