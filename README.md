# Modbus 高速抄表上位机（modbus_fast_poll）

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
![Platform: Windows](https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-blue)
![Qt: 6.5](https://img.shields.io/badge/Qt-6.5.3-41cd52)
![Language: C++17](https://img.shields.io/badge/C%2B%2B-17-00599c)

一款面向 Modbus RTU 从站的 **高速轮询采集 + 链路诊断** 工具，提供 **Windows 图形界面** 和 **命令行 CLI（JSON 输出，方便脚本 / AI 调用）** 两种使用方式。

*A high-speed Modbus RTU polling and link-diagnostics tool for Windows (Qt 6 / C++17), with a desktop GUI and a JSON CLI for scripting and AI agents.*

普通的串口调试助手只能一帧一帧手动收发；本项目关注的是：**以可配置的单帧节拍持续轮询，并准确测量每一帧的耗时、成功率与超拍情况**，帮助定位高速抄表中的性能瓶颈。

---

## 它能做什么

| 场景 | 说明 |
|---|---|
| 高速 Modbus RTU 轮询 | 停等式单帧调度，目标周期最低 1 ms 可配；支持 1~2 个采集段循环读取（功能码 `0x03`） |
| 链路耗时诊断 | 记录每帧 `t0/t1/t2/t3`，统计发送耗时、从站响应延时、报文响应时长、端到端往返的最小/平均/最大/P95/P99 |
| 超时与异常定位 | 区分成功 / 超时 / CRC 错 / 异常码 / 帧错 / 可疑帧；统计帧间隔、超拍次数与比例 |
| 寄存器浮点解析 | 每 2 个寄存器按 32 位 IEEE754 浮点解析（高字在前 ABCD），实时表格与 CSV 中都显示「浮点值」 |
| 按帧号插入控制报文 | 最多 4 条规则：在第 N 个常规帧后插入一包自定义报文（如 DO 闭合/断开），一次触发，独立统计 |
| 报文校验与 CRC 计算 | 校验 HEX 格式、长度、CRC16、从站地址、功能码、字段范围；一键按当前内容追加 2 字节 CRC |
| 数据导出 | 一键导出逐帧明细 CSV + 汇总 CSV（UTF-8 BOM，可直接用 Excel 打开） |
| 无界面自动化 | `modbus_cli.exe` 支持轮询、校验、CRC、串口枚举、FTDI 延迟查询，全部输出 JSON |
| FTDI 延迟排查 | 读取/设置 USB-RS485（FTDI）适配器的 LatencyTimer，排查 16 ms 延迟造成的响应分包与超时 |

**适用场景**：Modbus 从站高频采集性能评估、从站响应时间测试、串口/USB-485 链路抖动分析、DO/寄存器控制报文定时插入、自动化测试数据采集。

**不适用场景**：通用 Modbus 组态软件、点表导入、曲线/历史数据库、多串口并发、多主站、TCP 网关（本项目只做单串口 Modbus RTU）。

---

## 快速开始（图形界面）

### 1. 运行

从 [Releases](../../releases) 下载绿色版 zip 并解压，直接运行 `modbus_fast_poll.exe`。

- 系统要求：Windows 10/11 x64
- 精简版不含 VC 运行库安装包，目标机器需已安装 **VC++ 2015-2022 x64 运行库**
- 如果机器无硬件显卡加速（虚拟机/远程桌面等），请使用完整版（含 `opengl32sw.dll`）

### 2. 五步完成一次采集

1. **串口**：选择串口号（可点「刷新」）、波特率、校验位、停止位（数据位固定 8）。
2. **轮询参数**：设置「目标周期(单帧)」和「响应超时(单帧)」，默认 `20 ms` / `100 ms`。
3. **采集段**：配置最多 2 段，每段填写从站地址（1~247）、起始寄存器（支持 `0x2000` 或十进制）、寄存器数量（1~125），勾选启用。
4. **插入数据包（可选）**：最多 4 条规则，设置「第 N 包后」和完整 HEX 请求帧。
   - 输入后点「校验」检查报文；
   - 改了前面的数据但不会算 CRC，点「算CRC」会在当前内容末尾追加 2 字节 CRC；
   - 默认预填了 4 条 DO 控制示例报文，**默认未启用**。
5. 点 **开始轮询** 查看「实时数据」与「统计」，点 **导出 CSV** 保存明细和汇总。

界面支持自由缩放、最大化，配置区可滚动；配置区/结果区、实时数据/统计区之间可拖拽分隔条调整高度。

### 3. 数据与统计怎么看

- **实时数据表**：每个寄存器一行（地址、十进制、十六进制、浮点值）；浮点值显示在每对的第 1 行。
- **帧计数**：成功 / 超时 / CRC 错 / 异常码 / 帧错 / 可疑 / 成功率（段1、段2、合计、插入包分开统计）。
- **耗时统计**：发送耗时、从站响应延时、报文响应时长、端到端往返的 最小/平均/最大/P95/P99。
- **单帧节拍**：帧间隔、单帧时长、帧次、超拍次数与比例（插入包造成的扰动不计入常规帧节拍）。

> 时标 `t0~t3` 为**上位机视角**（API/驱动时刻），不是 RS485 引脚电平时刻。

---

## 命令行 CLI（供脚本 / AI 调用）

发布包中同时包含控制台程序 `modbus_cli.exe`，与 GUI 共用同一套协议、串口和轮询引擎。所有业务命令输出 **UTF-8 JSON**。

```powershell
# 帮助
.\modbus_cli.exe help

# 列出串口（含描述、VID/PID、FTDI LatencyTimer）
.\modbus_cli.exe ports

# 按当前输入的全部字节计算 CRC 并追加 2 字节（纯追加，不判断长度/功能码）
.\modbus_cli.exe crc --hex "01 05 00 00 FF 00"

# 校验请求帧（--append-crc 先补 CRC）；可同时校验响应并解析寄存器/浮点值
.\modbus_cli.exe validate --request "01 03 00 00 00 02 C4 0B" --response "01 03 04 43 5C 04 EB 6D 2A"

# 轮询：COM7 38400，单帧间隔 50ms，超时 100ms，读从站1 0x2000 起 2 个寄存器，采样 3 秒，导出 CSV 和 JSON
.\modbus_cli.exe poll --port COM7 --baud 38400 --period 50 --timeout 100 `
    --seg 1,0x2000,2 --duration 3 --csv out.csv --output result.json

# 读 10 个常规帧后停止，并在 JSON 中包含逐帧明细
.\modbus_cli.exe poll --port COM7 --baud 38400 --seg 1,0x2000,2 --frames 10 --include-records

# 第 1 个常规帧后插入 DO1 闭合报文（最多 4 条规则，格式 <frame>:<HEX>）
.\modbus_cli.exe poll --port COM7 --seg 1,0x2000,2 --insert "1:01050000FF008C3A" --duration 2

# 查询 / 修改 FTDI LatencyTimer（修改需要管理员权限）
.\modbus_cli.exe ftdi --port COM7
.\modbus_cli.exe ftdi --port COM7 --set-ms 1
```

### `poll` 选项

| 选项 | 说明 |
|---|---|
| `--port COMx` | 串口名（必填） |
| `--baud` / `--parity` / `--stopbits` | 默认 `115200` / `none` / `1` |
| `--period <ms>` / `--timeout <ms>` | 单帧目标周期（默认 20）/ 单帧响应超时（默认 100） |
| `--seg <slave>,<start>,<count>` | 采集段，最多 2 个（可重复）；`start` 支持 `0x2000` 或十进制；`count` 1~125 |
| `--insert <frame>:<HEX>` | 插入规则，最多 4 条（可重复），在第 frame 个常规帧后插入该请求帧 |
| `--duration <秒>` | 轮询时长（默认 5）；与 `--frames` 二选一 |
| `--frames <n>` | 收到 n 个常规帧后停止 |
| `--csv <detail.csv>` | 导出明细 CSV，并在同目录自动生成 `_summary.csv` |
| `--include-records` | JSON 中包含逐帧记录数组（t0~t3、结果、寄存器、浮点值、插入帧收发 HEX） |
| `--output <file>` | 同时把 JSON 写入文件 |

### 输出与退出码

- 输出 JSON 结构包含：`config`、`summary`（含各段/合计/插入包计数与耗时统计、节拍统计）、`segments[]`（最近寄存器值与浮点值）、`inserted`、可选 `csv` 与 `records`。
- 退出码：`0` 成功；`2` 参数/配置错误；`3` 运行期错误（串口打开/读写/导出失败）；`4` 报文校验不通过（`validate`）。
- `poll` 只要正常跑完即返回 `0`，帧级超时、CRC 错等统计从 JSON 中的 `summary.counts` / `segments[].counts` / `inserted.counts` 读取。

---

## CSV 导出

「导出 CSV」会生成两个文件：

- `<name>.csv`：每帧一行的明细
- `<name>_summary.csv`：运行配置与汇总统计

明细列包括：

```text
序号, 轮次, 段, 从站地址, 起始寄存器, 寄存器数量,
本地时间(t0), t0相对(ms), t1(ms), t2(ms), t3(ms),
发送耗时(ms), 从站响应延时(ms), 报文响应时长(ms), 端到端往返(ms),
帧间隔(ms), 结果, 异常码, 可疑, 寄存器值, 浮点值,
类型(常规/插入#k), 请求报文(HEX), 响应报文(HEX)
```

汇总包括：运行参数、各段配置、总帧次、超拍次数与比例、各段/合计/插入包计数、各耗时分布（最小/平均/最大/P95/P99）、帧间隔与单帧时长统计。

---

## 关键设计说明

- **单帧节拍**：帧序按启用段循环（段1→段2→段1…）；每帧等待 `下一帧起始 = max(上一帧 t0 + 目标周期, 上一帧 t3 + T3.5)`。
  - 目标周期与响应超时均按**单次读写**定义，与启用段数无关。
  - `T3.5`：波特率 > 19200 时取 1.75 ms；否则取 `3.5 × 10 / 波特率` 秒。
  - 超时从 `t1` 起算，不重试；失败后清空接收缓冲并仍保证下一帧前 ≥ T3.5。
- **插入数据包**：在第 N 个常规帧完成并满足 T3.5 后按规则顺序执行，每条规则每次开始只触发一次；不占常规帧编号；单独统计，不混入段1/段2与常规节拍统计。
- **浮点解析**：每 2 个寄存器组成 32 位 IEEE754 浮点数，高字在前（ABCD），例如 `0x435C 0x04EB → 220.0192`；奇数末尾寄存器忽略。
- **响应校验**：只接受「功能码匹配 + CRC 正确 + 长度符合期望」的帧；支持的请求功能码为 `01/02/03/04/05/06/0F/10`。
- **超拍判定**：帧间隔 > 目标周期 + 0.5 ms。

---

## 从源码构建

### 环境要求

- Windows 10/11 x64
- Visual Studio 2019（MSVC x64，含 C++ 桌面开发工具）
- Qt 6.5.3 `msvc2019_64`（`Core`、`Gui`、`Widgets`、`SerialPort`、`Test`）
- CMake ≥ 3.16、Ninja

> `build.ps1` 默认写死了本机路径（VS2019 Community 与 `D:/Qt/6.5.3/msvc2019_64`）；如你的安装位置不同，请修改 `build.ps1` 中的对应路径。

### 编译与测试

在仓库根目录执行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Test
```

- 构建产物输出到源码外的 `..\work\modbus_fast_poll\build\`
- 同时生成 `modbus_fast_poll.exe`（GUI）与 `modbus_cli.exe`（CLI）
- `-Clean` 清理重配；`-BuildType Debug` 切换 Debug；`-NoTools` 只编主程序跳过测试
- `.ps1` 脚本需保持 **UTF-8 with BOM** 编码（PowerShell 5.1 要求）

### 测试

5 个 Qt Test 目标：`test_protocol`（协议/浮点/CRC）、`test_stats`（统计/CSV）、`test_engine`（调度/插入包/超时）、`test_cli`（CLI 行为）、`test_gui`（界面/校验/布局）。

### 打包发布

```bat
build_release.bat
```

- 默认生成**精简版**绿色包（不含 `vc_redist.x64.exe` 与 `opengl32sw.dll`）
- 完整版：`build_release.bat -d`；或 `.\tools\build_release.ps1 -Full`
- 发布目录同时包含 `modbus_fast_poll.exe` 与 `modbus_cli.exe`
- 产物位于 `..\work\modbus_fast_poll\`（不进入版本控制）

---

## 项目结构

```text
modbus_fast_poll/
├── CMakeLists.txt
├── build.ps1 / build_release.bat / tools/    # 构建、打包、发布自检
├── resources/                                # 图标与 Windows 资源
├── src/
│   ├── PollTypes.h                           # 配置、帧记录、统计快照等数据结构
│   ├── protocol/                             # CRC16、Modbus RTU 报文解析/校验、浮点解析
│   ├── io/                                   # 串口抽象、Win32 串口实现、FTDI LatencyTimer
│   ├── engine/                               # 轮询调度引擎、统计累计
│   ├── export/                               # CSV 导出
│   ├── ui/                                   # Qt Widgets 主界面
│   └── cli/                                  # 命令行程序（modbus_cli.exe）
└── tests/                                    # 协议/统计/引擎/CLI/GUI 单元测试
```

---

## 常见问题排查

**1. 偶发超时 / 定周期采样不稳定**
- 用 `modbus_cli.exe ports` 或界面查看串口是否为 FTDI 设备及 `latency_ms`；默认 16 ms 会把响应到达时间量化到 16 ms 节拍，可尝试改为 `1 ms`（需管理员权限，修改后重新插拔或重启设备生效）。
- 先加大响应超时测试（如 300~500 ms）：若仍超时且从站计数值无变化，说明请求可能未送达/未被从站执行，重点查总线干扰、接线、适配器和从站接收。
- 单帧实际耗时受波特率、寄存器数量、从站周转时间和 USB 延迟共同限制；目标周期低于线速下界时必然「超拍」，界面会显示理论最短单帧。

**2. 串口打开失败**
- 确认串口号未被 GUI 上位机、串口助手或其他进程占用；换 USB 口重试；检查设备管理器驱动。

**3. 精简版启动崩溃（提示找不到 Qt platform plugin）**
- 目标机器缺少软件 OpenGL 回退时，请改用完整版发布包（`-d` / `-Full`），或安装 VC++ 运行库并确认显卡驱动正常。

**4. 浮点值看起来不对**
- 本项目按「高字在前（ABCD）、每 2 个寄存器」解析；如果设备使用低字在前（CDAB）或其它字节序，解析结果会不同，需要按设备手册确认或调整解析方式。

**5. 想启用插入报文控制 DO**
- 插入规则会真实向总线发送写报文，请确认从站地址、功能码与现场接线安全；默认示例规则未启用。

---

## 许可证

[MIT License](LICENSE) © 2026
