#include "protocol/ModbusRtu.h"

#include "protocol/Crc16.h"

#include <cmath>
#include <cstring>

QByteArray buildReadHolding(quint8 addr, quint16 startReg, quint16 count)
{
    QByteArray adu;
    adu.reserve(8);
    adu.append(static_cast<char>(addr));
    adu.append(static_cast<char>(0x03));
    adu.append(static_cast<char>((startReg >> 8) & 0xFFu));
    adu.append(static_cast<char>(startReg & 0xFFu));
    adu.append(static_cast<char>((count >> 8) & 0xFFu));
    adu.append(static_cast<char>(count & 0xFFu));
    appendCrc(adu);
    return adu;
}

int expectedResponseLength(const QByteArray& partial, quint8 addr, quint16 count)
{
    if (partial.size() >= 2 &&
        static_cast<quint8>(partial.at(0)) == addr &&
        static_cast<quint8>(partial.at(1)) == 0x83) {
        return 5;
    }
    return 5 + 2 * static_cast<int>(count);
}

FrameResult parseReadHolding(const QByteArray& raw, quint8 addr, quint16 count,
                             QVector<quint16>* regs, quint8* exceptionCode)
{
    if (regs)
        regs->clear();
    if (exceptionCode)
        *exceptionCode = 0;

    if (raw.size() < 5)
        return FrameResult::FrameError;

    if (static_cast<quint8>(raw.at(0)) != addr)
        return FrameResult::FrameError;

    const quint8 fc = static_cast<quint8>(raw.at(1));
    if (fc == 0x83) {
        if (raw.size() != 5)
            return FrameResult::FrameError;
        if (!crcValid(raw))
            return FrameResult::CrcError;
        if (exceptionCode)
            *exceptionCode = static_cast<quint8>(raw.at(2));
        return FrameResult::ExceptionCode;
    }

    if (fc != 0x03)
        return FrameResult::FrameError;

    const int expectedLen = 5 + 2 * static_cast<int>(count);
    if (raw.size() != expectedLen)
        return FrameResult::FrameError;

    const quint8 byteCount = static_cast<quint8>(raw.at(2));
    if (static_cast<int>(byteCount) != 2 * static_cast<int>(count))
        return FrameResult::FrameError;

    if (!crcValid(raw))
        return FrameResult::CrcError;

    if (regs) {
        regs->reserve(count);
        for (int i = 0; i < static_cast<int>(count); ++i) {
            const quint16 v = static_cast<quint16>(
                (static_cast<quint16>(static_cast<quint8>(raw.at(3 + 2 * i))) << 8) |
                static_cast<quint8>(raw.at(4 + 2 * i)));
            regs->append(v);
        }
    }
    return FrameResult::Ok;
}

bool parseHexBytes(const QString& text, QByteArray* out, QString* err)
{
    if (out)
        out->clear();
    auto fail = [&](const QString& msg) {
        if (err)
            *err = msg;
        return false;
    };

    const QString s = text.trimmed();
    if (s.isEmpty())
        return fail(QStringLiteral("报文为空"));

    QString filtered;
    filtered.reserve(s.size());
    for (int i = 0; i < s.size(); ++i) {
        const QChar ch = s.at(i);
        if (ch == QLatin1Char(' ') || ch == QLatin1Char('\t') || ch == QLatin1Char('\n') ||
            ch == QLatin1Char('\r') || ch == QLatin1Char(',') || ch == QLatin1Char(';') ||
            ch == QLatin1Char(':') || ch == QLatin1Char('_') || ch == QLatin1Char('-')) {
            continue;
        }
        if (ch == QLatin1Char('0') && i + 1 < s.size() &&
            (s.at(i + 1) == QLatin1Char('x') || s.at(i + 1) == QLatin1Char('X'))) {
            ++i;
            continue;
        }
        const ushort u = ch.unicode();
        const bool isHex = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F');
        if (!isHex)
            return fail(QStringLiteral("包含非十六进制字符 '%1'").arg(ch));
        filtered.append(ch);
    }
    if (filtered.isEmpty())
        return fail(QStringLiteral("报文为空"));
    if (filtered.size() % 2 != 0)
        return fail(QStringLiteral("十六进制字符数量必须为偶数（当前 %1 个）").arg(filtered.size()));
    if (out)
        *out = QByteArray::fromHex(filtered.toLatin1());
    if (err)
        err->clear();
    return true;
}

QString bytesToHexString(const QByteArray& bytes)
{
    QString out;
    out.reserve(bytes.size() * 3);
    for (int i = 0; i < bytes.size(); ++i) {
        if (i > 0)
            out += QLatin1Char(' ');
        out += QString::asprintf("%02X", int(static_cast<quint8>(bytes.at(i))));
    }
    return out;
}

ModbusRequestInfo analyzeModbusRequest(const QByteArray& request)
{
    ModbusRequestInfo info;
    auto fail = [&](const QString& msg) {
        info.valid = false;
        info.error = msg;
        return info;
    };

    if (request.size() < 4)
        return fail(QStringLiteral("报文过短：至少 4 字节（当前 %1 字节）").arg(request.size()));
    if (request.size() > 256)
        return fail(QStringLiteral("报文过长：最多 256 字节（当前 %1 字节）").arg(request.size()));

    const quint8 addr = static_cast<quint8>(request.at(0));
    const quint8 fc = static_cast<quint8>(request.at(1));

    if (!crcValid(request)) {
        const int payloadLen = request.size() - 2;
        const quint16 calc = modbusCrc16(reinterpret_cast<const quint8*>(request.constData()), payloadLen);
        const quint16 tail = static_cast<quint16>(
            static_cast<quint8>(request.at(payloadLen)) |
            (static_cast<quint16>(static_cast<quint8>(request.at(payloadLen + 1))) << 8));
        auto hb = [](quint8 v) { return QString::asprintf("%02X", int(v)); };
        return fail(QStringLiteral("CRC 校验失败：尾部为 %1 %2，按内容计算应为 %3 %4")
                        .arg(hb(quint8(tail & 0xFFu)), hb(quint8(tail >> 8)),
                             hb(quint8(calc & 0xFFu)), hb(quint8((calc >> 8) & 0xFFu))));
    }

    if (addr < 1 || addr > 247)
        return fail(QStringLiteral("从站地址无效：%1（应为 1~247）").arg(int(addr)));

    auto hex4 = [](quint16 v) { return QString::asprintf("0x%04X", int(v)); };
    auto be16 = [](const QByteArray& b, int off) {
        return static_cast<quint16>((static_cast<quint16>(static_cast<quint8>(b.at(off))) << 8) |
                                    static_cast<quint8>(b.at(off + 1)));
    };

    switch (fc) {
    case 0x01:
    case 0x02:
    case 0x03:
    case 0x04: {
        if (request.size() != 8)
            return fail(QStringLiteral("功能码 0x%1 请求帧长度应为 8 字节（当前 %2 字节）")
                            .arg(QString::asprintf("%02X", int(fc))).arg(request.size()));
        const quint16 start = be16(request, 2);
        const quint16 qty = be16(request, 4);
        QString name;
        if (fc == 0x03 || fc == 0x04) {
            if (qty < 1 || qty > 125)
                return fail(QStringLiteral("数量超出 1~125（当前 %1）").arg(int(qty)));
            info.expectedNormalLength = 5 + 2 * int(qty);
            name = (fc == 0x03) ? QStringLiteral("读保持寄存器") : QStringLiteral("读输入寄存器");
        } else {
            if (qty < 1 || qty > 2000)
                return fail(QStringLiteral("数量超出 1~2000（当前 %1）").arg(int(qty)));
            info.expectedNormalLength = 5 + (int(qty) + 7) / 8;
            name = (fc == 0x01) ? QStringLiteral("读线圈") : QStringLiteral("读离散输入");
        }
        info.slaveAddr = addr;
        info.function = fc;
        info.address = start;
        info.quantity = qty;
        info.valid = true;
        info.summary = QStringLiteral("%1 从站=%2 起始=%3 数量=%4，期望响应 %5 字节")
                           .arg(name).arg(int(addr)).arg(hex4(start)).arg(int(qty)).arg(info.expectedNormalLength);
        return info;
    }
    case 0x05: {
        if (request.size() != 8)
            return fail(QStringLiteral("功能码 05 请求帧长度应为 8 字节（当前 %1 字节）").arg(request.size()));
        const quint16 coilAddr = be16(request, 2);
        const quint16 value = be16(request, 4);
        if (value != 0x0000 && value != 0xFF00)
            return fail(QStringLiteral("写单线圈值无效：%1（应为 0x0000 或 0xFF00）").arg(hex4(value)));
        info.slaveAddr = addr;
        info.function = fc;
        info.address = coilAddr;
        info.quantity = value;
        info.expectedNormalLength = 8;
        info.valid = true;
        info.summary = QStringLiteral("写单线圈 从站=%1 地址=%2 值=%3，期望响应 8 字节（回显）")
                           .arg(int(addr)).arg(hex4(coilAddr))
                           .arg(value == 0xFF00 ? QStringLiteral("ON") : QStringLiteral("OFF"));
        return info;
    }
    case 0x06: {
        if (request.size() != 8)
            return fail(QStringLiteral("功能码 06 请求帧长度应为 8 字节（当前 %1 字节）").arg(request.size()));
        const quint16 reg = be16(request, 2);
        const quint16 value = be16(request, 4);
        info.slaveAddr = addr;
        info.function = fc;
        info.address = reg;
        info.quantity = value;
        info.expectedNormalLength = 8;
        info.valid = true;
        info.summary = QStringLiteral("写单寄存器 从站=%1 寄存器=%2 值=%3（%4），期望响应 8 字节（回显）")
                           .arg(int(addr)).arg(hex4(reg)).arg(int(value)).arg(hex4(value));
        return info;
    }
    case 0x0F:
    case 0x10: {
        if (request.size() < 9)
            return fail(QStringLiteral("功能码 %1 请求帧至少 9 字节（当前 %2 字节）")
                            .arg(QString::asprintf("%02X", int(fc))).arg(request.size()));
        const quint16 start = be16(request, 2);
        const quint16 qty = be16(request, 4);
        const int byteCount = int(static_cast<quint8>(request.at(6)));
        if (request.size() != 9 + byteCount)
            return fail(QStringLiteral("字节计数不符：第 7 字节为 %1，帧长应为 %2 字节（当前 %3 字节）")
                            .arg(byteCount).arg(9 + byteCount).arg(request.size()));
        if (fc == 0x0F) {
            if (qty < 1 || qty > 1968)
                return fail(QStringLiteral("数量超出 1~1968（当前 %1）").arg(int(qty)));
            const int needBytes = (int(qty) + 7) / 8;
            if (byteCount != needBytes)
                return fail(QStringLiteral("字节计数不符：数量 %1 对应 %2 字节，实际为 %3 字节")
                                .arg(int(qty)).arg(needBytes).arg(byteCount));
            info.summary = QStringLiteral("写多线圈 从站=%1 起始=%2 数量=%3，期望响应 8 字节")
                               .arg(int(addr)).arg(hex4(start)).arg(int(qty));
        } else {
            if (qty < 1 || qty > 123)
                return fail(QStringLiteral("数量超出 1~123（当前 %1）").arg(int(qty)));
            if (byteCount != 2 * int(qty))
                return fail(QStringLiteral("字节计数不符：数量 %1 对应 %2 字节，实际为 %3 字节")
                                .arg(int(qty)).arg(2 * int(qty)).arg(byteCount));
            info.summary = QStringLiteral("写多寄存器 从站=%1 起始=%2 数量=%3，期望响应 8 字节")
                               .arg(int(addr)).arg(hex4(start)).arg(int(qty));
        }
        info.slaveAddr = addr;
        info.function = fc;
        info.address = start;
        info.quantity = qty;
        info.expectedNormalLength = 8;
        info.valid = true;
        return info;
    }
    default:
        return fail(QStringLiteral("不支持的功能码 0x%1（支持 01/02/03/04/05/06/0F/10）")
                        .arg(QString::asprintf("%02X", int(fc))));
    }
}

float registersToFloat32(quint16 highWord, quint16 lowWord)
{
    const quint32 bits = (quint32(highWord) << 16) | quint32(lowWord);
    float value = 0.0f;
    static_assert(sizeof(value) == sizeof(bits), "float must be 32-bit");
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

QString formatFloat32Value(float value)
{
    if (!std::isfinite(value))
        return QStringLiteral("—");
    return QString::number(double(value), 'g', 7);
}

QStringList registerFloatTexts(const QVector<quint16>& regs)
{
    QStringList out;
    out.reserve(regs.size() / 2);
    for (int i = 0; i + 1 < regs.size(); i += 2)
        out << formatFloat32Value(registersToFloat32(regs.at(i), regs.at(i + 1)));
    return out;
}

bool appendModbusCrc(const QByteArray& input, QByteArray* out, QString* err)
{
    if (out)
        out->clear();
    if (input.isEmpty()) {
        if (err)
            *err = QStringLiteral("报文为空，请先填入数据");
        return false;
    }

    QByteArray result = input;
    const quint16 crc = modbusCrc16(reinterpret_cast<const quint8*>(input.constData()), input.size());
    result.append(static_cast<char>(crc & 0xFFu));
    result.append(static_cast<char>((crc >> 8) & 0xFFu));
    if (out)
        *out = result;
    if (err)
        err->clear();
    return true;
}

int expectedResponseLengthFor(const QByteArray& partial, const ModbusRequestInfo& info)
{
    if (!info.valid || info.expectedNormalLength <= 0)
        return 5;
    if (partial.size() >= 2 &&
        static_cast<quint8>(partial.at(0)) == info.slaveAddr &&
        static_cast<quint8>(partial.at(1)) == static_cast<quint8>(info.function | 0x80)) {
        return 5;
    }
    return info.expectedNormalLength;
}

FrameResult parseResponseForRequest(const QByteArray& raw, const QByteArray& request,
                                    const ModbusRequestInfo& info,
                                    QVector<quint16>* regs, quint8* exceptionCode)
{
    if (regs)
        regs->clear();
    if (exceptionCode)
        *exceptionCode = 0;
    if (!info.valid)
        return FrameResult::FrameError;
    if (raw.size() < 5)
        return FrameResult::FrameError;
    if (static_cast<quint8>(raw.at(0)) != info.slaveAddr)
        return FrameResult::FrameError;

    const quint8 fc = static_cast<quint8>(raw.at(1));
    if (fc == static_cast<quint8>(info.function | 0x80)) {
        if (raw.size() != 5)
            return FrameResult::FrameError;
        if (!crcValid(raw))
            return FrameResult::CrcError;
        if (exceptionCode)
            *exceptionCode = static_cast<quint8>(raw.at(2));
        return FrameResult::ExceptionCode;
    }
    if (fc != info.function)
        return FrameResult::FrameError;

    switch (info.function) {
    case 0x01:
    case 0x02: {
        if (raw.size() != info.expectedNormalLength)
            return FrameResult::FrameError;
        const quint8 byteCount = static_cast<quint8>(raw.at(2));
        if (int(byteCount) != (int(info.quantity) + 7) / 8)
            return FrameResult::FrameError;
        if (!crcValid(raw))
            return FrameResult::CrcError;
        return FrameResult::Ok;
    }
    case 0x03:
    case 0x04: {
        if (raw.size() != info.expectedNormalLength)
            return FrameResult::FrameError;
        const quint8 byteCount = static_cast<quint8>(raw.at(2));
        if (int(byteCount) != 2 * int(info.quantity))
            return FrameResult::FrameError;
        if (!crcValid(raw))
            return FrameResult::CrcError;
        if (regs) {
            regs->reserve(info.quantity);
            for (int i = 0; i < int(info.quantity); ++i) {
                const quint16 v = static_cast<quint16>(
                    (static_cast<quint16>(static_cast<quint8>(raw.at(3 + 2 * i))) << 8) |
                    static_cast<quint8>(raw.at(4 + 2 * i)));
                regs->append(v);
            }
        }
        return FrameResult::Ok;
    }
    case 0x05:
    case 0x06: {
        if (raw.size() != 8)
            return FrameResult::FrameError;
        if (request.size() < 8 || raw.left(6) != request.left(6))
            return FrameResult::FrameError;
        if (!crcValid(raw))
            return FrameResult::CrcError;
        return FrameResult::Ok;
    }
    case 0x0F:
    case 0x10: {
        if (raw.size() != 8)
            return FrameResult::FrameError;
        if (request.size() < 8 || raw.mid(2, 4) != request.mid(2, 4))
            return FrameResult::FrameError;
        if (!crcValid(raw))
            return FrameResult::CrcError;
        return FrameResult::Ok;
    }
    default:
        return FrameResult::FrameError;
    }
}
