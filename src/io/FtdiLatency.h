#pragma once

#include <QString>

// FTDI USB 转串口（VCP 驱动）的 LatencyTimer 读写与设备重启。
//
// LatencyTimer 是驱动层的「接收攒批上报」定时器（默认 16 ms）：芯片收到不足 USB 包
// 长度的数据时要等定时器到点才上报给系统，导致 Modbus 应答到达时间被量化到 16 ms
// 节拍上。它不在 DCB 里，Win32 串口 API 无设置接口，只能写设备参数（注册表
// HKLM\SYSTEM\CurrentControlSet\Enum\FTDIBUS\<hwid>\<inst>\Device Parameters\LatencyTimer）
// 并重启该设备节点后生效；写操作需要管理员权限。
namespace FtdiLatency {

struct Info {
    bool found = false;      // 找到以该 COM 口名出现的 FTDI VCP 设备
    int latencyMs = -1;      // 当前 LatencyTimer；注册表无该项时按驱动默认 16 处理
    QString instanceId;      // 例如 FTDIBUS\VID_0403+PID_6015+D30JYQF7A\0000
    QString error;           // 读取失败时的错误描述（空表示正常）
};

// 按 COM 口名查找 FTDI 设备并读取 LatencyTimer（只读，无需管理员权限）
Info query(const QString& portName);

// 提权子进程入口（--set-ftdi-latency <COMx> <ms> 时在 main 中直接调用，不建 GUI）。
// 返回码：0 成功（或已是目标值）；2 参数非法；3 未找到 FTDI 设备；
//         4 写注册表失败；5 重启设备失败。
int helperMain(const QString& portName, int latencyMs);

// 以管理员身份（UAC）启动本 exe 的 --set-ftdi-latency 子命令并等待其结束。
// 返回 true 表示子进程退出码为 0。
bool setElevated(const QString& portName, int latencyMs, int timeoutMs,
                 int* exitCodeOut, QString* error);

// 把 helperMain 返回码转成中文错误描述
QString exitCodeText(int exitCode);

} // namespace FtdiLatency
