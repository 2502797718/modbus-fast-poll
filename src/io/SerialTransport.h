#pragma once

#include "PollTypes.h"

#include <QByteArray>
#include <QString>
#include <QtGlobal>

// 串口传输抽象：采集线程独占；测试可注入 FakeTransport
class SerialTransport {
public:
    virtual ~SerialTransport() = default;

    // 按配置打开串口；失败返回 false 并写 err
    virtual bool open(const SerialConfig& cfg, QString* err) = 0;
    virtual void close() = 0;

    // 同步发完全部字节（timeoutMs 为上限）；失败返回 false 并写 err
    virtual bool writeAll(const QByteArray& data, int timeoutMs, QString* err) = 0;

    // 阻塞到有新字节到达或 deadlineNs：out 追加读到的字节；
    // 返回 >0 字节数、0 = 到截止（或调用方给的切片截止）、<0 = 错误
    virtual int waitAndRead(QByteArray& out, qint64 deadlineNs) = 0;

    virtual void purge() = 0;
};
