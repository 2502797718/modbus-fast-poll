#pragma once

#include "io/SerialTransport.h"
#include "protocol/Crc16.h"
#include "protocol/ModbusRtu.h"

#include <QByteArray>
#include <QHash>
#include <QVector>
#include <QtGlobal>

#include <chrono>
#include <thread>

// 测试用假串口：按请求内容生成 Modbus 响应，并模拟响应延迟 / 丢包 / 异常 / CRC 错 / 错帧。
// 所有行为在引擎启动前配置，运行期只在引擎线程访问，测试在 wait() 返回后读取计数。
class FakeTransport : public SerialTransport {
public:
    enum class Kind {
        Ok,
        NoResponse,
        Exception,
        CrcError,
        BadAddr,
        BadFc,
        BadByteCount,
        Raw
    };

    struct Behavior {
        Kind kind = Kind::Ok;
        int delayMs = 3;
        quint16 baseValue = 0x1000;
        quint8 exceptionCode = 0x02;
        QByteArray raw;
        bool failWrite = false;
    };

    struct WriteInfo {
        QByteArray request;
        qint64 tNs = 0;
        quint8 addr = 0;
        quint8 fc = 0x03;
        quint16 startReg = 0;
        quint16 regCount = 0;
    };

    // 按 (从站地址, 起始寄存器) 指定行为；未指定时用 defaultBehavior
    Behavior defaultBehavior;
    QHash<quint32, Behavior> behaviors;
    // 可选：优先按写入顺序消费的脚本；消费完后回落到 behaviors/defaultBehavior
    QVector<Behavior> sequence;

    // 观测数据
    QVector<WriteInfo> writes;
    int openCount = 0;
    int closeCount = 0;
    int purgeCount = 0;

    // 故障注入
    bool failOpen = false;
    QString openError = QStringLiteral("模拟打开串口失败");

    void setBehavior(quint8 addr, quint16 startReg, const Behavior& b)
    {
        behaviors.insert(key(addr, startReg), b);
    }

    static Behavior okBehavior(int delayMs, quint16 baseValue = 0x1000)
    {
        Behavior b;
        b.kind = Kind::Ok;
        b.delayMs = delayMs;
        b.baseValue = baseValue;
        return b;
    }

    static Behavior noResponseBehavior()
    {
        Behavior b;
        b.kind = Kind::NoResponse;
        return b;
    }

    static Behavior exceptionBehavior(quint8 code, int delayMs = 2)
    {
        Behavior b;
        b.kind = Kind::Exception;
        b.delayMs = delayMs;
        b.exceptionCode = code;
        return b;
    }

    static Behavior crcErrorBehavior(int delayMs = 2, quint16 baseValue = 0x1000)
    {
        Behavior b;
        b.kind = Kind::CrcError;
        b.delayMs = delayMs;
        b.baseValue = baseValue;
        return b;
    }

    static Behavior badFcBehavior(int delayMs = 1, quint16 baseValue = 0x1000)
    {
        Behavior b;
        b.kind = Kind::BadFc;
        b.delayMs = delayMs;
        b.baseValue = baseValue;
        return b;
    }

    static Behavior badAddrBehavior(int delayMs = 1, quint16 baseValue = 0x1000)
    {
        Behavior b;
        b.kind = Kind::BadAddr;
        b.delayMs = delayMs;
        b.baseValue = baseValue;
        return b;
    }

    static Behavior badByteCountBehavior(int delayMs = 1, quint16 baseValue = 0x1000)
    {
        Behavior b;
        b.kind = Kind::BadByteCount;
        b.delayMs = delayMs;
        b.baseValue = baseValue;
        return b;
    }

    bool open(const SerialConfig&, QString* err) override
    {
        ++openCount;
        if (failOpen) {
            if (err)
                *err = openError;
            return false;
        }
        return true;
    }

    void close() override
    {
        ++closeCount;
    }

    bool writeAll(const QByteArray& data, int, QString* err) override
    {
        WriteInfo info;
        info.request = data;
        info.tNs = nowNs();
        if (data.size() >= 8) {
            info.addr = static_cast<quint8>(data.at(0));
            info.fc = static_cast<quint8>(data.at(1));
            info.startReg = static_cast<quint16>((static_cast<quint16>(static_cast<quint8>(data.at(2))) << 8) |
                                                 static_cast<quint8>(data.at(3)));
            info.regCount = static_cast<quint16>((static_cast<quint16>(static_cast<quint8>(data.at(4))) << 8) |
                                                 static_cast<quint8>(data.at(5)));
        } else if (data.size() >= 2) {
            info.fc = static_cast<quint8>(data.at(1));
        }
        writes.push_back(info);

        Behavior b = nextBehavior(info);
        if (b.failWrite) {
            if (err)
                *err = QStringLiteral("模拟写串口失败");
            return false;
        }

        m_pending = true;
        m_pendingDelivered = false;
        m_pendingNoResponse = (b.kind == Kind::NoResponse);
        m_pendingResponse = buildResponse(b, info);
        if (b.kind != Kind::NoResponse && m_pendingResponse.isEmpty())
            m_pendingNoResponse = true;
        // 响应时间从 writeAll 返回（t1）起算
        m_pendingReadyNs = nowNs() + qint64(b.delayMs) * 1000000LL;
        return true;
    }

    int waitAndRead(QByteArray& out, qint64 deadlineNs) override
    {
        if (!m_pending)
            return 0;

        if (m_pendingNoResponse || m_pendingDelivered) {
            waitUntilNs(deadlineNs);
            return 0;
        }

        if (m_pendingReadyNs > deadlineNs) {
            waitUntilNs(deadlineNs);
            return 0;
        }

        waitUntilNs(m_pendingReadyNs);
        if (nowNs() < m_pendingReadyNs) {
            waitUntilNs(deadlineNs);
            return 0;
        }
        if (m_pendingResponse.isEmpty()) {
            waitUntilNs(deadlineNs);
            return 0;
        }

        out.append(m_pendingResponse);
        m_pendingDelivered = true;
        return m_pendingResponse.size();
    }

    void purge() override
    {
        ++purgeCount;
    }

private:
    static quint32 key(quint8 addr, quint16 startReg)
    {
        return (quint32(addr) << 16) | quint32(startReg);
    }

    static qint64 nowNs()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    static void waitUntilNs(qint64 deadlineNs)
    {
        for (;;) {
            const qint64 remain = deadlineNs - nowNs();
            if (remain <= 0)
                return;
            if (remain > 2000000) {
                std::this_thread::sleep_for(std::chrono::nanoseconds(remain - 1000000));
            } else {
                while (nowNs() < deadlineNs)
                    std::this_thread::yield();
                return;
            }
        }
    }

    Behavior nextBehavior(const WriteInfo& info)
    {
        if (m_sequencePos < sequence.size())
            return sequence.at(m_sequencePos++);
        return behaviors.value(key(info.addr, info.startReg), defaultBehavior);
    }

    static QByteArray makeOkFrame(quint8 addr, quint16 count, quint16 baseValue, quint8 fc = 0x03)
    {
        QByteArray f;
        f.append(static_cast<char>(addr));
        f.append(static_cast<char>(fc));
        f.append(static_cast<char>(2 * int(count) & 0xFF));
        for (int i = 0; i < int(count); ++i) {
            const quint16 v = static_cast<quint16>(baseValue + i);
            f.append(static_cast<char>((v >> 8) & 0xFF));
            f.append(static_cast<char>(v & 0xFF));
        }
        appendCrc(f);
        return f;
    }

    static QByteArray normalResponse(const WriteInfo& info, quint16 baseValue)
    {
        const QByteArray& req = info.request;
        if (info.fc == 0x05 || info.fc == 0x06) {
            return req; // 写单线圈/单寄存器：回显请求
        }
        if (info.fc == 0x0F || info.fc == 0x10) {
            if (req.size() < 8)
                return QByteArray();
            QByteArray f = req.left(6);
            appendCrc(f);
            return f;
        }
        if (info.fc == 0x01 || info.fc == 0x02) {
            const int nbytes = (int(info.regCount) + 7) / 8;
            QByteArray f;
            f.append(static_cast<char>(info.addr));
            f.append(static_cast<char>(info.fc));
            f.append(static_cast<char>(nbytes & 0xFF));
            for (int i = 0; i < nbytes; ++i)
                f.append(static_cast<char>(static_cast<quint8>(baseValue + i)));
            appendCrc(f);
            return f;
        }
        // 0x03 / 0x04 及未知功能码走寄存器响应
        const quint8 fc = (info.fc == 0x04) ? 0x04 : 0x03;
        return makeOkFrame(info.addr, info.regCount, baseValue, fc);
    }

    static QByteArray buildResponse(const Behavior& b, const WriteInfo& info)
    {
        const quint8 addr = info.addr;
        const quint16 count = info.regCount;
        switch (b.kind) {
        case Kind::Ok:
            return normalResponse(info, b.baseValue);
        case Kind::NoResponse:
            return QByteArray();
        case Kind::Exception: {
            QByteArray f;
            f.append(static_cast<char>(addr));
            f.append(static_cast<char>(0x80 | (info.fc & 0x7F)));
            f.append(static_cast<char>(b.exceptionCode));
            appendCrc(f);
            return f;
        }
        case Kind::CrcError: {
            QByteArray f = normalResponse(info, b.baseValue);
            if (!f.isEmpty())
                f[f.size() - 1] = static_cast<char>(static_cast<quint8>(f.at(f.size() - 1)) ^ 0xFF);
            return f;
        }
        case Kind::BadAddr: {
            const quint8 bad = static_cast<quint8>(addr == 255 ? 1 : addr + 1);
            QByteArray f = makeOkFrame(bad, count, b.baseValue);
            return f;
        }
        case Kind::BadFc: {
            QByteArray f;
            f.append(static_cast<char>(addr));
            f.append(static_cast<char>(0x04));
            f.append(static_cast<char>(2 * int(count) & 0xFF));
            for (int i = 0; i < int(count); ++i) {
                const quint16 v = static_cast<quint16>(b.baseValue + i);
                f.append(static_cast<char>((v >> 8) & 0xFF));
                f.append(static_cast<char>(v & 0xFF));
            }
            appendCrc(f);
            return f;
        }
        case Kind::BadByteCount: {
            QByteArray f;
            f.append(static_cast<char>(addr));
            f.append(static_cast<char>(0x03));
            f.append(static_cast<char>((2 * int(count) + 1) & 0xFF));
            for (int i = 0; i < int(count); ++i) {
                const quint16 v = static_cast<quint16>(b.baseValue + i);
                f.append(static_cast<char>((v >> 8) & 0xFF));
                f.append(static_cast<char>(v & 0xFF));
            }
            appendCrc(f);
            return f;
        }
        case Kind::Raw:
            return b.raw;
        }
        return QByteArray();
    }

    bool m_pending = false;
    bool m_pendingDelivered = false;
    bool m_pendingNoResponse = false;
    qint64 m_pendingReadyNs = 0;
    QByteArray m_pendingResponse;
    int m_sequencePos = 0;
};
