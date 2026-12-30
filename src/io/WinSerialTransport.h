#pragma once

#include "io/SerialTransport.h"

#include <memory>

// 原始 Win32 OVERLAPPED 串口实现：精确控制写完成 / 首字节 / 收齐的时刻
class WinSerialTransport : public SerialTransport {
public:
    WinSerialTransport();
    ~WinSerialTransport() override;

    WinSerialTransport(const WinSerialTransport&) = delete;
    WinSerialTransport& operator=(const WinSerialTransport&) = delete;

    bool open(const SerialConfig& cfg, QString* err) override;
    void close() override;
    bool writeAll(const QByteArray& data, int timeoutMs, QString* err) override;
    int waitAndRead(QByteArray& out, qint64 deadlineNs) override;
    void purge() override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
