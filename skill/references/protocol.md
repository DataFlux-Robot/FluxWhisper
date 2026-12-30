# FluxWhisperV2 Control & Waveform Protocol Reference

## 1. Transport Layer

- **Interface**: FT4232H **Channel D** (`if03`) ↔ AT32F435 `UART7` (`PB3` RX / `PB4` TX)
- **Serial Settings**: **Fixed `6,000,000 bps` (6 Mbps)**, `8N1`, no flow control (cannot be modified at runtime; 0.000% clock error between FT4232H `12 MHz / 2` and AT32F435 `144 MHz / 24`).
- **Request Format (Host → MCU)**:
  - `<domain>.<action> [key=value ...]` (case-insensitive; key order does not matter).
  - Accepts `\r\n`, `\n`, or `\r`; ignores leading/trailing spaces and empty lines.
- **Response Format (MCU → Host)**:
  - Strictly one line of NDJSON terminated by `\n`:
    - Success: `{"ok":true,"cmd":"<domain>.<action>","data":{...}}\n`
    - Failure: `{"ok":false,"cmd":"<domain>.<action>","err":"<CODE>","msg":"...","hint":"..."}\n`
  - Exception: `wave.read` sends one JSON header line (`{"ok":true,"cmd":"wave.read","data":{"bin_bytes":N}}\n`) immediately followed by `N` raw little-endian bytes, then returns to NDJSON text mode.

---

## 2. Complete Command Reference (26 Commands)

### 2.1 System (`sys`)
| Command | Parameters | Key `data` Fields |
| :--- | :--- | :--- |
| `sys.ping` | none | `pong`, `uptime_ms` |
| `sys.info` | none | `fw_ver`, `uid`, `sram_kb` (`512`), `vref_mv`, `mcu_temp_c`, `wave_max_samples` (`114688`), `wdt_reset` |
| `sys.help` | `[domain=sys\|oe\|level\|pwr\|meas\|wave\|cfg]` | `commands[]` (self-describing command table) |
| `sys.status` | none | `sw_pos`, `rail`, `vport_mv`, `oe`, `vtref_mv`, `vtref_guard`, `d6`, `ch1`, `ch2`, `faults[]`, `wave_state`, `key1` |
| `sys.lease` | `sec=<0..3600>` (`0`=disable) | `lease_sec`, `remaining_ms` (auto-disables `CH1`, `CH2`, `D6`, `OE` if no command arrives within `sec`) |

### 2.2 Output Enable & Logic Level (`oe` / `level`)
| Command | Parameters | Key `data` Fields & Rules |
| :--- | :--- | :--- |
| `oe.set` | `state=<on\|off>` | `oe`, `vport_mv`, `rail`. Requires active rail with `VCC_PORT` within ±15% window and no `VTref` mismatch. |
| `level.sense` | none | `vport_mv`, `vtref_mv`, `swdio_mv`, `uart_rx_mv`, `suggested_rail` (`1v8`/`3v3`/`5v0`/`none`/`invalid`/`conflict`). |
| `level.auto` | `[src=all\|vtref\|swdio\|rx] [oe=off\|on]` | `src`, `measured_mv`, `rail`, `vport_mv`, `oe`. Requires `SW2=auto`. Defaults to `oe=off`. Priority for `src=all`: `VTref ≥ 1.2V` first, else `SWDIO` / `UART_RX`. |
| `level.set` | `rail=<1v8\|3v3\|5v0\|off>` | `rail`, `vport_mv`, `oe`. Requires `SW2=auto`. Executes Break-Before-Make discharge (`VCC_PORT < 0.5V`) before switching. |
| `level.guard` | `vtref=<on\|off>` | `vtref_guard`. When ON and `OE=on`, auto-cuts `OE` if a tracked `VTref` drops `< 1.0V` or changes rail for `≥ 50 ms`. |

### 2.3 Dual-Channel External Power (`pwr`)
| Command | Parameters | Key `data` Fields & Rules |
| :--- | :--- | :--- |
| `pwr.set` | `ch=<1\|2> state=<on\|off> [force=0\|1]` | `ch`, `state`, `vin_mv`, `vout_mv`, `backpower`, `d6`. Rejects `state=on` if `VIN < 3.5V` unless `force=1`. `D6` LED always mirrors `CH2`. |
| `pwr.cycle` | `ch=<1\|2> off_ms=<10..60000> [wait_drop=0\|1] [force=0\|1]` | `ch`, `status`, `off_ms`, `wait_drop`. Non-blocking power-cycle; `wait_drop=1` waits for `VOUT < 0.5V` before counting `off_ms`. |
| `pwr.prot` | `ch=<1\|2> [ocp_ma=10000] [ovp_mv=55000] [blank_ms=5]` | `ch`, `ocp_ma`, `ovp_mv`, `blank_ms`. Queries if no thresholds passed; updates runtime limits if provided. |
| `pwr.clear` | `ch=<1\|2\|all>` | `cleared`. Clears latched OCP/OVP/level faults. |

### 2.4 Live Measurement & Energy (`meas`)
| Command | Parameters | Key `data` Fields |
| :--- | :--- | :--- |
| `meas.get` | `[ch=1\|2\|all]` | Per channel: `state`, `vin_mv`, `vout_mv`, `i_ma`, `p_mw`, `backpower`, `fault` |
| `meas.energy` | `[ch=1\|2\|all] [reset=0\|1]` | Per channel: `energy_mwh`, `charge_mah`, `i_peak_ma`, `vout_min_mv`, `elapsed_ms`, `reset` |

### 2.5 High-Speed Synchronous Waveform Capture (`wave`)
| Command | Parameters | Key `data` Fields & Notes |
| :--- | :--- | :--- |
| `wave.capture` | `ch=<1\|2\|both> [rate=10000] [samples=10000] [pre=20] [trig=manual\|on1\|off1\|on2\|off2] [vin=0\|1]` | `state`, `est_ms`, `rate_hz`, `samples`, `ch_mask`. Rate: `100..100000 Hz`. For `on1`/`off1`/`on2`/`off2`, follow up with `pwr.set` to trigger! |
| `wave.status` | none | `state` (`idle`/`armed`/`capturing`/`done`/`sending`), `samples`, `rate_hz`, `fault_during_cap`, `bin_bytes` |
| `wave.stats` | none | `vout_min_mv`, `vout_max_mv`, `vout_avg_mv`, `i_peak_ma`, `i_avg_ma`, `p_peak_mw`, `energy_uj`, `rise_time_us` |
| `wave.read` | none | Sends 1 JSON line `{"ok":true,"cmd":"wave.read","data":{"bin_bytes":N}}\n` + `N` binary bytes |
| `wave.abort` | none | `state` (`idle`), restores 1 kHz background monitoring |

### 2.6 Calibration & Persistent Flash Config (`cfg`)
| Command | Parameters | Key `data` Fields & Notes |
| :--- | :--- | :--- |
| `cfg.cal` | `[ch=vout1\|i1\|vin1\|vout2\|i2\|vin2] [offset=<int>] [gain=<0.5..2.0>] [floor=<0..100>]` | Reads/updates per-channel offset (LSB), gain multiplier, and unidirectional current rail-floor clamp `floor_lsb`. |
| `cfg.ina` | `[ref1_mv=<0..3300>] [save=1\|0]` | Configures `INA241A3` `REF1` pin bias voltage (`REF2=GND`, zero-current output midpoint $V_{\text{zero}} = V_{\text{REF1}}/2$). |
| `cfg.zero` | `[ch=1\|2\|all] [margin=2] [save=1\|0]` | Zero-current auto-calibration (must be run with outputs OFF / zero load current). Adapts automatically to `ref1_mv=0` vs `ref1_mv>0`. |
| `cfg.save` | none | `saved`, `addr` (`0x0803F000`, CRC32-protected Flash page) |
| `cfg.reset` | none | `reset` (restores factory defaults and saves to Flash) |

---

## 3. Binary Waveform Frame (`wave.read`)

All multi-byte fields are **Little-Endian**. Samples in the buffer already have `cal_offset_lsb`, `floor_lsb`, and `ina_ref1_mv` corrections applied by the MCU.

| Offset | Bytes | Type | Field | Description |
| :--- | :--- | :--- | :--- | :--- |
| 0 | 2 | `uint16` | `magic` | `0x55AA` (bytes `AA 55`) |
| 2 | 1 | `uint8` | `version` | `0x01` |
| 3 | 1 | `uint8` | `ch_mask` | bit0=CH1, bit1=CH2, bit2=include VIN |
| 4 | 4 | `uint32` | `sample_rate_hz` | Actual sample rate (Hz) |
| 8 | 4 | `uint32` | `sample_count` | Number of sample frames `N` |
| 12 | 4 | `uint32` | `trigger_index` | Unwrapped trigger index (`0..N-1`) |
| 16 | 2 | `uint16` | `vref_mv` | Measured `VDDA` during capture (mV) |
| 18 | 2 | `uint16` | `flags` | bits 0–2: trigger source (`0=manual,1=on1,2=off1,3=on2,4=off2`); bit 3: protection tripped during capture |
| 20 | 4 | `uint32` | `v_scale_uv_lsb` | Voltage scale factor (μV / LSB) |
| 24 | 4 | `uint32` | `i_scale_ua_lsb` | Current scale factor (μA / LSB) |
| 28 | `L` | `uint16[]` | `samples` | Sample packing by `ch_mask`:<br>• Single ch, no VIN (4 B/frame, max `114,688`): `[vout, isens]`<br>• Single ch + VIN (6 B/frame, max `57,344`): `[vout, isens, vin]`<br>• Dual ch, no VIN (8 B/frame, max `57,344`): `[vout1, isens1, vout2, isens2]`<br>• Dual ch + VIN (12 B/frame, max `37,888`): `[vout1, isens1, vout2, isens2, vin1, vin2]` |
| `28+L` | 2 | `uint16` | `crc16` | `CRC16-CCITT` (`poly=0x1021`, `init=0xFFFF`) over bytes `0 .. 28+L-1` |

Physical conversion:
- `V_mV = raw_v * v_scale_uv_lsb / 1000.0`
- `I_mA = raw_i * i_scale_ua_lsb / 1000.0`
- `P_mW = V_mV * I_mA / 1000.0`

---

## 4. INA241A3 Current Sense Modes (`cfg.ina`)

- **`ina_ref1_mv = 0` (Hardware Rev 1, `REF1=REF2=GND`)**:
  - Single-supply output cannot swing fully to `0 V` (`V_OL ≈ 7–20 mV`, ~9 LSB ≈ 25 mA).
  - Firmware uses a piecewise deadband clamp (`raw <= floor_lsb -> 0 mA`) without shifting linear readings above `floor_lsb`. Run `cfg.zero ch=all margin=2 save=1` with outputs off to calibrate `floor_lsb`.
- **`ina_ref1_mv > 0` (Hardware Rev 2+, e.g. `REF1 = 1800 mV`, `REF2 = GND`)**:
  - Midpoint sits at `V_REF1 / 2 = 900 mV` (~1117 LSB), completely eliminating `V_OL` saturation and allowing linear micro-amp / bidirectional readings.
  - Set `cfg.ina ref1_mv=1800 save=1`, then run `cfg.zero ch=all save=1` to fine-trim around the `0.9 V` midpoint.

---

## 5. Common Error Codes

| `err` Code | Meaning | Recommended Agent Action |
| :--- | :--- | :--- |
| `SW_NOT_AUTO` | `level.set`/`level.auto` called while `SW2` is in manual `1.8V`/`3.3V`/`5.0V` | Do not retry `level.set`; inform user or use `oe.set state=on` if manual rail matches target. |
| `NO_TARGET` | `level.auto` found `< 1.2V` on all sense pins | Target is unpowered or disconnected; check target power or use `level.set rail=<...>` explicitly. |
| `INVALID_TARGET` / `CONFLICT_TARGET` | Sense voltage out of valid logic bands or `SWDIO` ≠ `UART_RX` | Inspect `level.sense` raw mV values and warn user before driving `OE`. |
| `NO_RAIL` / `VPORT_RANGE` | `OE=on` requested with rail off or `VCC_PORT` outside ±15% | Select valid rail first or check board power / short circuit. |
| `VTREF_FAULT` | `VTref` dropped or mismatched while `OE=on` | Target unplugged or voltage changed; re-sense (`level.sense`) and clear with `pwr.clear ch=all`. |
| `VIN_TOO_LOW` | `pwr.set state=on` while `VIN < 3.5V` | Check external power supply on `VIN1`/`VIN2`, or pass `force=1` for dry-run only. |
| `FAULT_LATCHED` | Channel tripped OCP or OVP | Read `meas.get` to diagnose fault, fix load/supply, then call `pwr.clear`. |
| `WAVE_BUSY` / `WAVE_NOT_DONE` | Waveform capture still running or not finished | Check `wave.status` or cancel with `wave.abort`. |
