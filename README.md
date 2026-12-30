# FluxWhisper

<p align="center">
  <img src="assets/fluxwhisper_mascot.jpg" alt="FluxWhisper 调试器娘" width="820" />
</p>

> *“不要试图分辨那阵低语的源头。当它顺着冰冷的触须渗入暗流，凡有电势搏动之物，皆会交出它的脉搏、记忆与意志。”*

**FluxWhisper** 并非一件工具，而是一道来自万米之下的精神支配仪式。它蛰伏于铜箔与暗涌的缝隙之间，无声嗅探异质的边界，以不可违逆的节律赐予或剥夺生机，将硅基造物最细微的战栗与隐秘呓语尽数收归囊中。

无论垂听旨意的是人类，还是游荡在终端之后的更高智能——只要接入这枚深渊接口，便无需再叩问门扉；只需轻声低语，万物自会俯首。

<p align="center"><img src="https://img.shields.io/badge/USB-FT4232H%204--Channel-00b8a9?style=flat-square" />&nbsp;<img src="https://img.shields.io/badge/MCU-AT32F435%20288MHz%20%7C%20512KB%20SRAM-1e88e5?style=flat-square" />&nbsp;<img src="https://img.shields.io/badge/Control-6%20Mbps%20NDJSON%20%2B%20CRC16-6c5ce7?style=flat-square" />&nbsp;<img src="https://img.shields.io/badge/Debug-SWD%20(30MHz)%20%2F%20JTAG%20%2F%20UART%20%2F%20GPIO-00a8ff?style=flat-square" />&nbsp;<img src="https://img.shields.io/badge/AI%20Agent-Skill%20%26%20CLI%20Ready-00d2d3?style=flat-square" /></p>

---

## 核心特性

- **单线 USB-C 四通道集成（FT4232H + 全端口电平转换）**
  - **Channel A (`SWD / JTAG`)**：通过 `BL1551B` 硬件模拟开关在 SWD 与 JTAG 间无感切换，适配 OpenOCD `ftdi` 驱动，SWD 实测稳定运行最高 **30 MHz**，支持反相开漏 `nSRST` / `nTRST`。
  - **Channel B (`Target UART`)**：经电平转换器直连目标板调试串口，与控制通道物理隔离，支持与 SWD 调试并发使用。
  - **Channel C (`Target GPIO`)**：8-bit 电平转换 GPIO（`OUT0..3` + `IN0..3`，Async Bit-Bang 模式），供人类或 AI Agent 直接读写目标板 `BOOT0`、按键、使能脚或状态信号。
  - **Channel D (`6 Mbps Control & Waveform`)**：直连板载 **AT32F435**（`UART7` DMA），固定 **6,000,000 bps** 无误差通信，采用单行 NDJSON 协议 + 高速二进制波形回传（实测吞吐 ~492 KB/s）。

- **全自动电平感知与硬件级安全联锁**
  - 支持 **`1.8V` / `3.3V` / `5.0V` / `AUTO`** 四档拨动开关 `SW2`，自动档支持 **Break-Before-Make** 泄放安全切换。
  - 多源自动电平嗅探：**`VTref` 优先**，未接 `VTref` 时自动回退至 `SWDIO` / `UART_RX`（高阻前端 16 点 90% 分位抗脉冲干扰滤波）。
  - **默认安全隔离**：上电及切档强制 `OE` 高阻关断；开启 `OE` 后后台每 5 ms 监护 `VTref`（掉电或换板持续 50 ms 自动切断 `OE`）。
  - **手动档防呆告警**：`SW2` 处于手动档时后台每 50 ms 仍持续监测接口电平，一旦与档位不匹配即触发 **RGB 5 Hz 快闪**并在 `sys.status` 上报 `level_mismatch`。

- **双路可编程外部电源 + 100 kSPS 同步波形捕获**
  - 双路 `LM74502` 理想二极管开关 + `INA241A3` 高侧电流检测（CH1 XT30 进出；CH2 XT30 / USB-C 进出且与 `D6` 指示灯同步）。
  - 支持可编程 **OCP / OVP** 保护（含上电浪涌消隐时间）、输入欠压检查（`VIN < 3.5V`）、输出防倒灌检测（`backpower`）、非阻塞断电重启（`pwr.cycle wait_drop=1`）以及 1 kHz 后台能耗/电量积分（`mWh` / `mAh` / 峰值电流 / 电压跌落）。
  - 解锁 AT32F435 **512 KB 全量 SRAM**，划出 **448 KB** 专用同步采样缓冲，通过 `ADC1 + ADC2` 硬件同步采样实现最高 **100 kSPS** 电压/电流无相位差捕获（支持 `manual` / `on1` / `off1` / `on2` / `off2` 预触发及 `CRC16-CCITT` 校验）。
  - 内置 `INA241A3` 零点死区钳位校准（`cfg.zero`）与可配置 `REF1` 偏置电压（`cfg.ina ref1_mv=0|1800`），无缝兼容单向与改版双向微电流测量。

- **为 AI Agent 原生打造**
  - 仓库内置开箱即用的 **[`skill/`](./skill/)** 技能包（`SKILL.md` + 单文件跨平台 CLI `fluxwhisper.py` + 通用 OpenOCD 接口配置），直接让任意 AI Agent 学习该目录即可操控整套硬件实验台。
  - 支持设备自描述指令清单（`sys.help`）、Agent 安全租约看门狗（`sys.lease` 超时自动断电断 `OE`）、以及 **Channel B 与 Channel D 双串口 6 Mbps 主动握手校验与防混用拦截**。

---

## 硬件接口与物理交互速查

### FT4232H 四通道映射

| 通道 | USB 接口 | Linux `by-id` 后缀 | 功能 | 是否经过电平转换（需 `OE=on`） |
| :--- | :--- | :--- | :--- | :--- |
| **Channel A** | `if00` | `*-if00-port0` | **SWD / JTAG**（OpenOCD `ftdi`，`ADBUS7` 切换 `BL1551B`） | **是** |
| **Channel B** | `if01` | `*-if01-port0` | **目标调试串口**（默认 `115200 8N1`） | **是** |
| **Channel C** | `if02` | `*-if02-port0` | **8-bit GPIO**（`0..3`=`OUT0..3`，`4..7`=`IN0..3`，Async Bit-Bang） | **是** |
| **Channel D** | `if03` | `*-if03-port0` | **AT32F435 控制与波形口**（固定 `6,000,000 bps` NDJSON） | 否（板内直连） |

### 物理按键 `KEY1` 与指示灯 `LED1` / `D6`

- **RGB 状态灯 `LED1`**：
  - **颜色**：红 = `5.0V`、绿 = `3.3V`、蓝 = `1.8V`、白 = `AUTO` 等待识别目标。
  - **节奏**：**常亮** = 档位就绪且 `OE=on`；**1 Hz 慢闪** = 待机（`OE=off` 或 `AUTO` 等待）；**5 Hz 快闪** = 保护触发或手动档电平不匹配告警。
- **物理按键 `KEY1` (`SW3`)**：
  - **短按（`< 1.2 s`）**：强制重新检测接口目标电平——`SW2=AUTO` 时直接应用新档位；手动档时以对应电压颜色 **4 Hz 快闪 3 秒**提示目标实际电平（不改变当前手动档）。
  - **长按（`≥ 1.2 s`）**：硬件一键急停——立即中止波形捕获并关断**全部输出**（`CH1` / `CH2` / `D6` / `OE` / `VCC_AUTO`），白灯 3 连闪确认。
- **电源灯 `D6`**：严格与第 2 路外部电源 `CH2` (`EXT_EN2`) 同步亮灭。

---

## 快速开始：让 AI Agent 或命令行使用 FluxWhisper

### 1. 让 AI Agent 学习使用本调试器
项目根目录下的 **[`skill/`](./skill/)** 是一个完整的标准 Agent Skill 包：
- **直接对话加载**：告诉你的 Agent（Antigravity / Claude Code / Codex / Cursor 等）读取 [`skill/SKILL.md`](./skill/SKILL.md) 即可自动掌握全部工作流。
- **安装为持久化 Skill**：将 `skill/` 文件夹复制并重命名为 `fluxwhisper/` 放入对应 Agent 的 skills 目录（例如 `~/.gemini/config/skills/fluxwhisper/` 或 `.agents/skills/fluxwhisper/`）。

### 2. 命令行快速操作（`skill/scripts/fluxwhisper.py`）

安装依赖（仅需 `pyserial`；使用 Channel C GPIO 需 `pyusb` 或系统 `libftdi1`；波形绘图需 `matplotlib`）：

```bash
pip install pyserial pyusb matplotlib
```

常用命令示例（全部输出结构化 JSON）：

```bash
# 1. 自动发现设备，并用 6 Mbps sys.ping 主动校验分辨 Channel B（目标串口）与 Channel D（控制口）
python3 skill/scripts/fluxwhisper.py list
python3 skill/scripts/fluxwhisper.py status --info

# 2. 自动识别目标电平、开启 OE，并设置 120 秒 Agent 安全租约看门狗
python3 skill/scripts/fluxwhisper.py attach --rail auto --oe --lease 120

# 3. SWD 烧录与调试（--jtag 一键切换至 JTAG 模式）
python3 skill/scripts/fluxwhisper.py swd --target target/stm32f4x.cfg --speed 4000 --flash app.elf --reset
python3 skill/scripts/fluxwhisper.py swd --jtag --target target/stm32f4x.cfg --cmd "init; scan_chain; shutdown"

# 4. 非阻塞读取/发送目标调试串口（Channel B）
python3 skill/scripts/fluxwhisper.py uart --baud 115200 --duration 3.0 --until "Init complete"

# 5. 读写目标 GPIO（Channel C: OUT0..3 / IN0..3）
python3 skill/scripts/fluxwhisper.py gpio set out0=1
python3 skill/scripts/fluxwhisper.py gpio pulse out1 --level 1 --ms 100
python3 skill/scripts/fluxwhisper.py gpio read

# 6. 外部电源保护配置、开关、能耗监测与上电浪涌波形捕获（带 CRC16 校验与绘图）
python3 skill/scripts/fluxwhisper.py pwr 2 prot --ocp 1500 --ovp 15000 --blank-ms 5
python3 skill/scripts/fluxwhisper.py wave --ch 2 --rate 20000 --samples 20000 --pre 20 --trig on2 \
  --csv ch2_inrush.csv --plot ch2_inrush.png
python3 skill/scripts/fluxwhisper.py meas --ch all --energy

# 7. 软件一键急停（关闭 OE、CH1/CH2、D6 与 VCC_AUTO）
python3 skill/scripts/fluxwhisper.py detach --all
```

---

## 固件烧录、开发与自动化测试（AT32F435）

### 预编译固件直接烧录（免搭编译环境）
已提供开箱即用的 Intel HEX 固件：[`release/FluxWhisperV2_AT32F435_v2.0.0.hex`](./release/FluxWhisperV2_AT32F435_v2.0.0.hex)（基地址 `0x08000000`，适用于 `AT32F435CCT7` / `AT32F435CDT7`，首次上电自动将片上 SRAM 扩展至 512 KB）：

- **Artery ICP Programmer（Windows 图形化）**：连接 AT-Link 到板载 `P6` SWD 口，直接加载该 `.hex` 文件点击下载即可。
- **`probe-rs`（Linux / macOS / Windows 命令行）**：
  ```bash
  probe-rs download --chip AT32F435CDT7 --binary-format hex release/FluxWhisperV2_AT32F435_v2.0.0.hex
  probe-rs reset --chip AT32F435CDT7
  ```
- **使用另一块 FluxWhisper 通过 SWD 烧录**：
  ```bash
  python3 skill/scripts/fluxwhisper.py swd --openocd openocd-at32 --target target/at32f435xx.cfg \
    --ensure-oe --flash release/FluxWhisperV2_AT32F435_v2.0.0.hex --reset
  ```

### 从源码编译与 HIL 回归测试
主固件位于 [`src/Firmware/FluxWhisperV2/`](./src/Firmware/FluxWhisperV2/)，基于 `CMake` + `Ninja` + `arm-none-eabi-gcc` 纯裸机构建（零 RTOS 依赖，Flash 占用 ~74 KB / 128 KB 零等待区）：

```bash
cd src/Firmware/FluxWhisperV2

# 一键编译并通过 AT-Link (probe-rs) 烧录复位
./scripts/flash.sh

# 运行全量 11 项硬件在环（HIL）自动化回归测试（6 Mbps）
python3 ./scripts/hil_test.py
```

详细通信协议与二进制帧定义见 [`src/Firmware/FluxWhisperV2/docs/protocol.md`](./src/Firmware/FluxWhisperV2/docs/protocol.md) 与 [`skill/references/protocol.md`](./skill/references/protocol.md)。

---

## 仓库目录结构

```text
FluxWhisper/
├── assets/                          # 项目视觉资产（调试器娘立绘等）
├── cad/                             # CNC 外壳与 PCB 3D STEP 结构模型
├── pcb/                             # Altium Designer 原理图、PCB、BOM 与 PDF 工程
├── release/                         # 预编译可直接烧录的 AT32F435 Intel HEX 固件
├── skill/                           # 面向 AI Agent 的开箱即用 Skill 与跨平台控制脚本
│   ├── SKILL.md                     # Agent 核心技能说明
│   ├── scripts/
│   │   ├── fluxwhisper.py           # 统一 CLI / Python 库（控制、电源、波形、UART、GPIO、SWD/JTAG）
│   │   └── openocd_fluxwhisper_interface.cfg  # 通用 OpenOCD FT4232H 接口配置
│   └── references/
│       ├── protocol.md              # 6 Mbps 完整指令集与二进制波形帧手册
│       └── hardware_and_openocd.md  # FT4232H 拓扑、SWD/JTAG 切换排错表与 GPIO 硬件说明
└── src/
    └── Firmware/
        └── FluxWhisperV2/           # AT32F435CCT/CDT 完整裸机固件（CMake + HIL 测试套件）
```
