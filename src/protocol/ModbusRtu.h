#pragma once

#include "PollTypes.h"

#include <QByteArray>
#include <QStringList>
#include <QVector>

// 构建 0x03 读保持寄存器请求（8 字节，CRC 低字节在前）
QByteArray buildReadHolding(quint8 addr, quint16 startReg, quint16 count);

// 根据已收到的字节推断期望帧长：
//   - 已收到 >=2 字节且 [0]==addr、[1]==0x83（异常响应）→ 5
//   - 其余 → 5 + 2*count（正常响应）
int expectedResponseLength(const QByteArray& partial, quint8 addr, quint16 count);

// 解析并校验响应帧。regs / exceptionCode 可为空；失败时 regs 被清空。
FrameResult parseReadHolding(const QByteArray& raw, quint8 addr, quint16 count,
                             QVector<quint16>* regs = nullptr, quint8* exceptionCode = nullptr);

// 解析用户输入的 HEX 文本（允许空格、逗号、分号、冒号、下划线、短横线分隔，可带 0x 前缀）。
// 失败返回 false 并写 err；成功时 out 为原始字节。
bool parseHexBytes(const QString& text, QByteArray* out, QString* err);

// 原始字节转大写 HEX 文本（空格分隔：01 03 00 00 00 0A C5 CD）
QString bytesToHexString(const QByteArray& bytes);

// 用户自定义请求报文的校验/解析结果
struct ModbusRequestInfo {
    bool valid = false;
    QString error;               // 校验失败原因（valid=true 时为空）
    QString summary;             // 合法时的含义描述（含期望响应字节数）
    quint8 slaveAddr = 0;
    quint8 function = 0;
    quint16 address = 0;         // 起始寄存器/线圈地址；05/06 为寄存器/线圈地址
    quint16 quantity = 0;        // 寄存器/线圈数量；05/06 为写入值
    int expectedNormalLength = 0; // 正常响应期望字节数
};

// 校验并解析一条 Modbus RTU 请求帧（支持 01/02/03/04/05/06/0F/10）
ModbusRequestInfo analyzeModbusRequest(const QByteArray& request);

// 按当前填入的全部字节计算 Modbus CRC16，并在末尾追加 2 字节 CRC（低字节在前）。
// 不判断内容长度/功能码：out = input + CRC(input)。输入为空时返回 false。
bool appendModbusCrc(const QByteArray& input, QByteArray* out, QString* err);

// 按请求推断响应期望长度：匹配到异常响应头（从站地址 + 功能码|0x80）时返回 5，否则返回正常响应长度
int expectedResponseLengthFor(const QByteArray& partial, const ModbusRequestInfo& info);

// 按请求功能码解析并校验响应帧（正常响应结构/回显 + CRC + 异常码）
FrameResult parseResponseForRequest(const QByteArray& raw, const QByteArray& request,
                                    const ModbusRequestInfo& info,
                                    QVector<quint16>* regs = nullptr, quint8* exceptionCode = nullptr);

// 两个连续寄存器按 32 位 IEEE754 浮点解析：高字在前（highWord 为高 16 位，ABCD 顺序）。
// 例：0x435C 0x04EB → 220.0192...
float registersToFloat32(quint16 highWord, quint16 lowWord);

// 浮点显示文本（7 位有效数字；NaN/Inf 显示 —）
QString formatFloat32Value(float value);

// 把寄存器数组按每 2 个一组解析成浮点文本列表（末尾不足 2 个的寄存器忽略）
QStringList registerFloatTexts(const QVector<quint16>& regs);
