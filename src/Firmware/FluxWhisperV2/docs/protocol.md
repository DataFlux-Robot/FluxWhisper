# FluxWhisperV2 AT32F435 通信协议速查手册（Host / AI Agent）

本手册面向 **FluxWhisperV2** 上位机工具与 AI Agent / MCP Server 对接。

## 1. 物理接口与帧格式

- **控制与波形通道**：FT4232H **Channel D** ↔ AT32F435 `UART7`（`PB3` RX / `PB4` TX）
  - 串口参数：**固定 `6,000,000 bps`（6 Mbps）**, `8N1`, 无硬件流控（不可修改）
  - Linux 建议按 `/dev/serial/by-id/*FluxWhisper*if03*` 绑定，避免 `/dev/ttyUSB*` 序号漂移
- **开发调试日志口**：AT-Link 虚拟串口 ↔ AT32F435 `USART1`（`PA9` TX / `PA10` RX），`115200 8N1`（仅输出开发日志，不与 `UART7` 混杂）
- **请求格式（TX → MCU）**：
  - `<domain>.<action> [key=value ...]`（大小写不敏感，命名参数顺序无关）
  - 跨平台行尾兼容：同时接受 `\r\n`（Windows）、`\n`（Linux）、`\r`；自动合并 `\r\n`、忽略首尾空格与空行
- **响应格式（MCU → RX）**：
  - 每条命令严格返回一行标准 NDJSON，以 `\n` 结尾：
    - 成功：`{"ok":true,"cmd":"<domain>.<action>","data":{...}}\n`
    - 失败：`{"ok":false,"cmd":"<domain>.<action>","err":"<CODE>","msg":"...","hint":"..."}\n`
  - 仅 `wave.read` 在返回一行 JSON 元数据后紧跟定长小端序二进制帧，发完自动回到文本模式

## 2. 指令全集

### 2.1 系统域 (`sys`)
| 指令 | 参数 | 返回 `data` 字段 |
| :--- | :--- | :--- |
| `sys.ping` | 无 | `pong`, `uptime_ms` |
| `sys.info` | 无 | `fw_ver`, `uid`, `sram_kb` (`512`), `vref_mv`, `mcu_temp_c`, `wave_max_samples` (`114688`), `wdt_reset` |
| `sys.help` | `[domain=sys\|oe\|level\|pwr\|meas\|wave\|cfg]` | `commands[]`（设备自描述能力清单） |
| `sys.status` | 无 | `sw_pos`, `rail`, `vport_mv`, `oe`, `vtref_mv`, `vtref_guard`, `d6`, `ch1`, `ch2`, `faults[]`, `wave_state`, `key1` |
| `sys.lease` | `[sec=0..3600]`（0=关闭） | `lease_sec`, `remaining_ms`（超时后自动关断 `EXT_EN1/2`、`D6` 与 `OE`） |

### 2.2 输出使能与电平域 (`oe` / `level`)
| 指令 | 参数 | 返回 `data` 字段 |
| :--- | :--- | :--- |
| `oe.set` | `state=<on\|off>` | `oe`, `vport_mv`, `rail`（受 `VCC_PORT` ±15% 窗口与 `VTref` 联锁约束） |
| `level.sense` | 无 | `vport_mv`, `vtref_mv`, `swdio_mv`, `uart_rx_mv`, `suggested_rail` |
| `level.auto` | `[src=all\|vtref\|swdio\|rx] [oe=off\|on]` | `src`, `measured_mv`, `rail`, `vport_mv`, `oe`（仅 `SW2=auto` 可用，默认不自动开 OE） |
| `level.set` | `rail=<1v8\|3v3\|5v0\|off>` | `rail`, `vport_mv`, `oe`（仅 `SW2=auto` 可用，执行 Break-Before-Make 泄放切换） |
| `level.guard` | `[vtref=on\|off]` | `vtref_guard`（开启后 `OE=on` 时监测到 `VTref` 掉电或换板持续 50 ms 自动切 `OE`） |

### 2.3 双路外部电源域 (`pwr`)
| 指令 | 参数 | 返回 `data` 字段 |
| :--- | :--- | :--- |
| `pwr.set` | `ch=<1\|2> state=<on\|off> [force=0\|1]` | `ch`, `state`, `vin_mv`, `vout_mv`, `backpower`, `d6`（`VIN<3.5V` 默认报 `VIN_TOO_LOW`，`force=1` 可忽略；CH2 与 `D6` 同步） |
| `pwr.cycle` | `ch=<1\|2> off_ms=<10..60000> [wait_drop=0\|1] [force=0\|1]` | `ch`, `status`, `off_ms`, `wait_drop` |
| `pwr.prot` | `ch=<1\|2> [ocp_ma=10000] [ovp_mv=55000] [blank_ms=5]` | `ch`, `ocp_ma`, `ovp_mv`, `blank_ms` |
| `pwr.clear` | `[ch=1\|2\|all]` | `cleared`（清除 OCP/OVP 及电平故障锁存） |

### 2.4 测量与能耗域 (`meas`)
| 指令 | 参数 | 返回 `data` 字段 |
| :--- | :--- | :--- |
| `meas.get` | `[ch=1\|2\|all]` | `state`, `vin_mv`, `vout_mv`, `i_ma`, `p_mw`, `backpower`, `fault` |
| `meas.energy` | `[ch=1\|2\|all] [reset=0\|1]` | `energy_mwh`, `charge_mah`, `i_peak_ma`, `vout_min_mv`, `elapsed_ms`, `reset` |

### 2.5 高速同步波形域 (`wave`)
| 指令 | 参数 | 返回 `data` 字段 |
| :--- | :--- | :--- |
| `wave.capture` | `ch=<1\|2\|both> [rate=10000] [samples=10000] [pre=20] [trig=manual\|on1\|off1\|on2\|off2] [vin=0\|1]` | `state`, `est_ms`, `rate_hz`, `samples`, `ch_mask` |
| `wave.status` | 无 | `state` (`idle`/`armed`/`capturing`/`done`/`sending`), `samples`, `rate_hz`, `fault_during_cap`, `bin_bytes` |
| `wave.stats` | 无 | `vout_min_mv`, `vout_max_mv`, `vout_avg_mv`, `i_peak_ma`, `i_avg_ma`, `p_peak_mw`, `energy_uj`, `rise_time_us` |
| `wave.read` | 无 | 先回 JSON `{"ok":true,"cmd":"wave.read","data":{"bin_bytes":N}}\n`，紧接 `N` 字节二进制帧 |
| `wave.abort` | 无 | `state` (`idle`)，恢复 1 kHz 常态监测 |

### 2.6 配置与校准域 (`cfg`)
| 指令 | 参数 | 返回 `data` 字段 |
| :--- | :--- | :--- |
| `cfg.cal` | `[ch=vout1\|i1\|vin1\|vout2\|i2\|vin2] [offset=-500..500] [gain=0.5..2.0] [floor=0..100]` | 读取或更新线性区零偏/增益及单电源电流死区钳位阈值 `floor_lsb` |
| `cfg.ina` | `[ref1_mv=0..3300] [save=1\|0]` | 配置 `INA241A3` 的 `REF1` 引脚参考电压（`REF2` 固定接 GND，零点中值 $V_{\text{zero}} = V_{\text{REF1}}/2$）：当前版设 `ref1_mv=0`（单电源死区钳位），改版 `REF1=1.8V` 后设 `ref1_mv=1800 save=1`（零点移至 `0.9 V` 全线性，支持双向/微电流测量） |
| `cfg.zero` | `[ch=1\|2\|all] [margin=2] [save=1\|0]` | 自动适配当前 `ina_ref1_mv` 模式：`ref1_mv=0` 时测量轨底 `V_OL` 并设置死区钳位；`ref1_mv>0` 时围绕 $V_{\text{REF1}}/2$ 精调线性零点并校验硬件电压一致性 |
| `cfg.save` | 无 | `saved`, `addr`（写入非零等待 Flash 末尾页 `0x0803F000`，含 CRC32） |
| `cfg.reset` | 无 | `reset`（恢复出厂默认值并保存至 Flash） |

## 3. 二进制波形帧格式（`wave.read`）

所有多字节字段均为 **Little-Endian**：

| 偏移 | 长度 | 字段 | 说明 |
| :--- | :--- | :--- | :--- |
| 0 | 2 | `magic` | `0x55AA`（字节序 `0xAA, 0x55`） |
| 2 | 1 | `version` | `0x01` |
| 3 | 1 | `ch_mask` | bit0=CH1, bit1=CH2, bit2=含 VIN |
| 4 | 4 | `sample_rate_hz` | 实际采样率（Hz） |
| 8 | 4 | `sample_count` | 采样组数 `N` |
| 12 | 4 | `trigger_index` | 触发点索引（已线性解卷，`0..N-1`） |
| 16 | 2 | `vref_mv` | 捕获时 `VDDA` 参考电压（mV） |
| 18 | 2 | `flags` | bit0–2=触发源（0=manual,1=on1,2=off1,3=on2,4=off2），bit3=捕获期间触发保护 |
| 20 | 4 | `v_scale_uv_lsb` | 电压换算系数（μV/LSB） |
| 24 | 4 | `i_scale_ua_lsb` | 电流换算系数（μA/LSB） |
| 28 | `payload_len` | `samples[]` | 12-bit 原始 ADC `uint16_t` 样本：<br>• 单通道无 VIN：`[vout, isens]`（4 B/组，最大 114,688 组）<br>• 单通道含 VIN：`[vout, isens, vin]`（6 B/组，最大 57,344 组）<br>• 双通道无 VIN：`[vout1, isens1, vout2, isens2]`（8 B/组，最大 57,344 组）<br>• 双通道含 VIN：`[vout1, isens1, vout2, isens2, vin1, vin2]`（12 B/组，最大 37,888 组） |
| `28+payload_len` | 2 | `crc16` | 偏移 `0..28+payload_len-1` 的 `CRC16-CCITT`（poly=`0x1021`, init=`0xFFFF`） |

## 4. 板载物理按键 `KEY1`（`SW3` / `PH3`）与 RGB 指示灯

- **短按（`< 1.2 s` 释放）**：重新执行全源目标电平检测（`VTref` / `SWDIO` / `UART_RX`），无论 `SW2` 当前处于哪个档位：
  - `SW2 = AUTO`：重新检测并自动切换到匹配电压档位（`OE` 保持安全关断；无目标时回到白灯 1 Hz 慢闪待机）。
  - `SW2 = 1.8V / 3.3V / 5.0V`（手动档）：在不改动当前手动硬件档位的前提下，使用 **RGB LED1 连续快闪 3 秒（4 Hz）** 提示检测到的目标电平颜色（蓝=`1.8V`、绿=`3.3V`、红=`5.0V`、白=无目标、紫=异常/冲突），3 秒后恢复原档位指示。
- **手动档电平不匹配后台告警**：当 `SW2` 位于手动档（`1.8V`/`3.3V`/`5.0V`）时，固件后台每 50 ms 持续监测目标接口电平（`OE=off` 时全源监测 `VTref`/`SWDIO`/`UART_RX`，`OE=on` 时监测 `VTref`）；一旦与手动档位不匹配持续 150 ms，立即触发 **RGB LED1 5 Hz 快闪** 并在 `sys.status` 的 `faults[]` 中上报 `"level_mismatch"`（切回匹配档位或拔掉目标后自动恢复）。
- **长按（按住 `≥ 1.2 s` 立即触发）**：一键急停关断**全部输出**——中止波形捕获、关断双路外部电源（`EXT_EN1` / `EXT_EN2` / `D6`）、关断电平转换器输出（`OE=off`），在 `AUTO` 档位同时关断 `VCC_AUTO` 开关，并触发白灯 3 次快闪确认。

## 5. 一键构建、烧录与自动化测试

```bash
cd /home/cfrpg/DataFlux/FluxWhisper/src/Firmware/FluxWhisperV2
./scripts/flash.sh
python3 ./scripts/hil_test.py
```
