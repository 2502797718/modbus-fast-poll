#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>
#include <QtGlobal>

// 双段采集上限、单段寄存器上限、帧记录环形缓冲容量
constexpr int kMaxSegments = 2;
constexpr int kMaxRegCount = 125;
constexpr int kMaxRecords = 100000;
constexpr int kMaxInsertRules = 4;

enum class Parity { None, Even, Odd };
enum class StopBits { One, Two };

struct SegmentConfig {
    bool enabled = true;
    quint8 slaveAddr = 1;
    quint16 startReg = 0;
    quint16 regCount = 10;
};

struct SerialConfig {
    QString portName;
    qint32 baudRate = 115200;
    Parity parity = Parity::None;
    StopBits stopBits = StopBits::One;
};

// 插入规则：在第 triggerFrame 个常规帧（全局跨段计数，从 1 起）完成且总线静默 T3.5 后插入一包用户报文。
// 每条规则每次「开始轮询」只触发一次；同帧号的多条规则按规则顺序依次插入。
struct InsertRule {
    bool enabled = false;
    quint64 triggerFrame = 1;
    QByteArray request;      // 用户提供的完整 Modbus RTU 请求帧（含 CRC，HEX 解析后的原始字节）
};

struct PollConfig {
    SerialConfig serial;
    // 单帧间隔：相邻两次单帧读写请求起始时刻（t0）的目标间隔，与启用段数无关
    int targetPeriodMs = 20;
    // 单帧响应超时：自该帧 t1 起算，不重试，与启用段数无关
    int timeoutMs = 100;
    SegmentConfig seg[kMaxSegments];
    InsertRule insert[kMaxInsertRules];
};

// 界面与引擎共用的默认配置：段1启用（0x0000/10），段2未启用（0x0010/10）
inline PollConfig defaultPollConfig()
{
    PollConfig c;
    c.serial.portName.clear();
    c.serial.baudRate = 115200;
    c.serial.parity = Parity::None;
    c.serial.stopBits = StopBits::One;
    c.targetPeriodMs = 20;
    c.timeoutMs = 100;
    c.seg[0].enabled = true;
    c.seg[0].slaveAddr = 1;
    c.seg[0].startReg = 0x0000;
    c.seg[0].regCount = 10;
    c.seg[1].enabled = false;
    c.seg[1].slaveAddr = 1;
    c.seg[1].startReg = 0x0010;
    c.seg[1].regCount = 10;
    // 预填 4 条 DO 控制默认报文（从站 1；默认均未启用，避免开始轮询即驱动 DO）
    c.insert[0].request = QByteArray::fromHex("01050000FF008C3A"); // DO1 闭合
    c.insert[1].request = QByteArray::fromHex("010500000000CDCA"); // DO1 断开
    c.insert[2].request = QByteArray::fromHex("01050001FF00DDFA"); // DO2 闭合
    c.insert[3].request = QByteArray::fromHex("0105000100009C0A"); // DO2 断开
    return c;
}

enum class FrameResult { Ok, Timeout, CrcError, ExceptionCode, FrameError };
enum class FrameKind { Regular, Insert };

struct FrameRecord {
    quint64 seq = 0;          // 全局帧序号，从 1（常规帧与插入帧统一编号）
    quint64 round = 0;        // 常规帧轮次号，从 1；插入帧沿用触发它的常规帧轮次
    quint8 segIndex = 0;      // 常规帧：0 / 1；插入帧无意义
    quint8 slaveAddr = 0;
    quint16 startReg = 0;
    quint16 regCount = 0;
    qint64 t0Ns = 0;
    qint64 t1Ns = 0;
    qint64 t2Ns = -1;         // -1 表示无首字节
    qint64 t3Ns = 0;
    qint64 wallMsAtT0 = 0;    // t0 的本地 UTC 毫秒
    double frameIntervalMs = -1;// 与上一常规帧 t0 的间隔；首帧、或中间夹有插入帧时为 -1（不计统计）
    double sendMs = -1;
    double slaveDelayMs = -1;
    double responseMs = -1;
    double e2eMs = -1;
    FrameResult result = FrameResult::Timeout;
    quint8 exceptionCode = 0;
    bool suspicious = false;
    QVector<quint16> regs;    // 仅 Ok 有值（插入帧为 03/04 读取时也可解析）
    // 以下仅插入帧填写
    FrameKind kind = FrameKind::Regular;
    quint8 insertIndex = 0;   // 规则下标 0~3（显示为 插入#k = insertIndex+1）
    quint64 triggerFrame = 0; // 触发该插入帧的常规帧序号（全局）
    QByteArray requestRaw;    // 原始请求报文
    QByteArray responseRaw;   // 实际收到的原始响应字节
};

struct MetricStat {
    quint64 n = 0;
    double min = 0;
    double avg = 0;
    double max = 0;
    double p95 = 0;
    double p99 = 0;
};

struct SegmentSnapshot {
    quint64 ok = 0;
    quint64 timeout = 0;
    quint64 crc = 0;
    quint64 exception = 0;
    quint64 frameErr = 0;
    quint64 suspicious = 0;
    quint64 lastExceptionCode = 0;
    MetricStat send;
    MetricStat slaveDelay;
    MetricStat response;
    MetricStat e2e;
    bool hasData = false;
    qint64 lastOkWallMs = 0;
    FrameResult lastResult = FrameResult::Timeout;
    double lastResponseMs = -1;
    qint64 lastFrameWallMs = -1; // 最近一帧的 t0 本地毫秒（成功或失败）
    QVector<quint16> lastRegs;
    quint16 lastStartReg = 0;
};

// 单帧节拍统计：目标周期按相邻两帧 t0 间隔计，与启用段数无关
struct CadenceSnapshot {
    quint64 frames = 0;          // 已统计的帧数
    quint64 overrun = 0;         // 帧间隔 > 目标周期 + 0.5 ms 的次数
    MetricStat interval;         // 相邻帧起始间隔 t0(k)-t0(k-1)；首帧不计
    MetricStat duration;         // 单帧时长 t3-t0（含失败帧）
    double lastIntervalMs = -1;  // 最近一次帧间隔；首帧为 -1
};

// 插入包单列统计：不计入段1/段2/合计与常规单帧节拍
struct InsertSnapshot {
    quint64 ok = 0;
    quint64 timeout = 0;
    quint64 crc = 0;
    quint64 exception = 0;
    quint64 frameErr = 0;
    quint64 suspicious = 0;
    quint64 lastExceptionCode = 0;
    MetricStat send;
    MetricStat slaveDelay;
    MetricStat response;
    MetricStat e2e;
    bool hasData = false;
    qint64 lastOkWallMs = 0;
    qint64 lastFrameWallMs = -1;
    FrameResult lastResult = FrameResult::Timeout;
    double lastResponseMs = -1;
    quint8 lastInsertIndex = 0;
    quint64 lastTriggerFrame = 0;
    QByteArray lastRequestRaw;
    QByteArray lastResponseRaw;
};

struct Snapshot {
    bool running = false;
    quint64 frames = 0;      // 本次运行累计帧记录数（常规帧 + 插入帧）
    quint64 recordCount = 0;
    quint64 recordCapacity = 0;
    qint64 runStartWallMs = 0;
    double runElapsedMs = 0;
    qint64 firstT0Ns = 0; // 本次运行首帧 t0（单调 ns），CSV 相对时间基准
    SegmentSnapshot seg[kMaxSegments];
    SegmentSnapshot total;
    InsertSnapshot inserted;
    CadenceSnapshot cadence;
    PollConfig config;
};

// Modbus RTU 帧间静默 T3.5（ms）：波特率 > 19200 固定 1.75 ms，否则 3.5 * 10 / baud
inline double t35MsForBaud(qint32 baudRate)
{
    if (baudRate <= 0) return 0.0;
    return baudRate > 19200 ? 1.75 : 35000.0 / double(baudRate);
}
