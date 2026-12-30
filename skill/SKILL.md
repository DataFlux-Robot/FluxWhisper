---
name: fluxwhisper
description: >-
  Operate the FluxWhisperV2 multi-function USB hardware debugger, SWD/JTAG adapter,
  target UART bridge, 8-bit level-shifted GPIO port (Channel C OUT0..3 / IN0..3),
  auto-voltage level shifter, dual-channel programmable power supply, and high-speed
  power waveform analyzer. Use whenever an agent needs to flash/debug an MCU over SWD
  or JTAG via FluxWhisper FT4232H, read or write target GPIOs, read or send target
  UART logs, detect or set target logic voltage (1.8V/3.3V/5.0V), control or
  power-cycle external target power channels (CH1/CH2) with OCP/OVP protection,
  measure voltage/current/power/energy, or capture synchronous voltage/current waveforms.
---

# FluxWhisperV2 Hardware Debugger Skill

FluxWhisperV2 integrates an **FT4232H** (4 USB channels behind a voltage-translated `74LXC8T245` front-end) and an **AT32F435** auxiliary controller into one USB-C bench instrument:

| FT4232H Channel | USB Interface | Linux `by-id` | Function | How Agent Uses It |
| :--- | :--- | :--- | :--- | :--- |
| **Channel A** | `if00` (MPSSE) | `*-if00-*` | Target **SWD / JTAG** (hardware `BL1551B` mux on `ADBUS7`) | `fluxwhisper.py swd` / OpenOCD `ftdi` (`openocd_fluxwhisper_interface.cfg`) |
| **Channel B** | `if01` (UART) | `*-if01-*` | Target **Debug UART** passthrough | `fluxwhisper.py uart` (non-interactive capture/send) |
| **Channel C** | `if02` (Bit-Bang) | `*-if02-*` | Target **8-bit GPIO**: bits `0..3` = **`OUT0..3`**, bits `4..7` = **`IN0..3`** | `fluxwhisper.py gpio` (Async Bit-Bang, `dir_mask=0x0F`) |
| **Channel D** | `if03` (UART) | `*-if03-*` | Internal **AT32F435 Control & Waveform Channel** | **Fixed `6,000,000 bps` (6 Mbps)** NDJSON via `fluxwhisper.py` |

All workflows are wrapped in [scripts/fluxwhisper.py](./scripts/fluxwhisper.py) (requires `pyserial`; `pyusb` or `libftdi1` for Channel C GPIO; optional `matplotlib` for waveform PNGs) and [scripts/openocd_fluxwhisper_interface.cfg](./scripts/openocd_fluxwhisper_interface.cfg).

---

## Mandatory Safety Rules

1. **Inspect before driving**: Start with `list` and `status` to verify `sw_pos`, `rail`, `vport_mv`, `vtref_mv`, `oe`, and `ch1`/`ch2`.
2. **Level-shifter `OE` defaults to OFF (Hi-Z)**: **Channel A (SWD/JTAG), Channel B (UART), and Channel C (GPIO)** ALL pass through the level shifter. None of them can talk to the target until a valid rail is active and `OE=on` (`attach --rail auto --oe`).
3. **Never blind-drive voltage**:
   - In `SW2=auto`, prefer `attach --rail auto --oe` so FluxWhisper senses `VTref`/`SWDIO`/`UART_RX` first.
   - In manual `SW2` (`1v8`/`3v3`/`5v0`), hardware fixes the rail (`level.set`/`level.auto` are rejected); confirm `vtref_mv` matches before enabling `OE`.
4. **Use a safety lease (`--lease`)**: Pass `--lease 120` (or `cmd sys.lease sec=120`) during automated runs so FluxWhisper auto-cuts `CH1`, `CH2`, `D6`, and `OE` if the host hangs.
5. **Respect `VIN_TOO_LOW` & OCP/OVP**: Set conservative `ocp_ma`/`ovp_mv` limits before powering unknown loads; never pass `--force` on a real unknown target unless intentionally dry-testing.
6. **Leave the bench safe**: Run `detach` (`OE=off`) or `detach --all` (software emergency stop: turns off `CH1`, `CH2`, `D6`, `OE`, `VCC_AUTO`). Physical **`KEY1` long-press (`≥ 1.2 s`)** also performs an instant hardware all-off.

---

## Quick Start & Core Workflows

### 1. Discover Boards & Distinguish Channel B vs Channel D Serial Ports

> **CRITICAL — Identifying FluxWhisper & Never Confusing Channel B vs Channel D!**
> - **How to identify a FluxWhisper FT4232H**: FluxWhisper uses standard FTDI `VID=0x0403 / PID=0x6011`. Every production FluxWhisper debugger has a USB **serial number starting with `FLUX`** (e.g. `FLUXBN34T9`). Always filter `0403:6011` devices by **`serial.startswith("FLUX")`** so unrelated FT4232H adapters on the same PC are ignored (blank-EEPROM boards fall back to 6 Mbps `sys.ping` verification).
> - **Never confuse the two serial ports (Channel B vs Channel D)**: Once OpenOCD (`if00`) and Channel C GPIO (`if02`) detach `ftdi_sio`, only **two** serial ports remain (`/dev/ttyUSB*` or `COMx`), and raw `/dev/ttyUSB*` numbers shift across re-plugs or hosts. Always distinguish them by **interface index + active 6 Mbps handshake**:
> - **Channel D (`if03`)** = FluxWhisper internal AT32F435 control/waveform port (**fixed `6,000,000 bps`**). It **always** responds to `sys.ping\r\n` at 6 Mbps with `{"ok":true,"cmd":"sys.ping","data":{"pong":true,...}}`.
> - **Channel B (`if01`)** = Target board debug UART passthrough (`115200` default, requires `OE=on`). It **never** responds to FluxWhisper's 6 Mbps `sys.ping`.
> - Always run `fluxwhisper.py list` first — it automatically verifies Channel D with a live `sys.ping @ 6 Mbps` and returns unambiguous `channel_d_control.port` vs `channel_b_target_uart.port` paths (plus `fluxwhisper.py` actively rejects swapping `--port` and `--uart-port`).

```bash
python3 scripts/fluxwhisper.py list
python3 scripts/fluxwhisper.py status --info
```
With multiple FluxWhisper boards connected, pass `--serial <SN>` to every command.

### 2. Detect Target Logic Voltage & Enable `OE`
```bash
# Auto-detect target voltage (SW2=auto) and enable OE + 120s safety lease:
python3 scripts/fluxwhisper.py attach --rail auto --oe --lease 120

# Explicitly select 3.3V in SW2=auto mode (e.g., when VTref is not wired):
python3 scripts/fluxwhisper.py attach --rail 3v3 --oe

# When SW2 is already on manual 1.8V / 3.3V / 5.0V:
python3 scripts/fluxwhisper.py attach --oe
```

### 3. FT4232H Channel A: Using SWD & Switching Between SWD and JTAG

> **Why agents get stuck on FluxWhisper FT4232H (READ THIS FIRST!):**
> 1. **Always use OpenOCD (`ftdi` driver)** — do NOT try `probe-rs` or `pyOCD` on Channel A, because FluxWhisper uses a hardware analog mux (`BL1551B` on `ADBUS7`) to switch between SWD and JTAG.
> 2. **SWD vs JTAG hardware switch (`ADBUS7 = 0x0080`)**:
>    - **`ADBUS7 = 1` → SWD mode** (`BL1551B` couples `ADBUS1/TDI` through `330 Ω` to `SWDIO`; `ADBUS2/TDO` reads `SWDIO`).
>    - **`ADBUS7 = 0` → JTAG mode** (standard 4-wire `TCK`/`TDI`/`TDO`/`TMS` + optional `nTRST` on `ADBUS5`).
>    - In OpenOCD, this is handled automatically by `ftdi layout_signal SWD_EN -data 0x0080` inside [openocd_fluxwhisper_interface.cfg](./scripts/openocd_fluxwhisper_interface.cfg): `transport select swd` drives `ADBUS7=1`, while `transport select jtag` drives `ADBUS7=0`.
> 3. **Never write custom `nSRST` / `nTRST` flags without `push_pull`**: `ADBUS4` (`SYSRST`) and `ADBUS5` (`ARM_NTRST`) drive **inverting open-drain NMOS (`Q1`/`Q2`)**. They MUST use `-data` (NOT `-ndata`) and `srst_push_pull` / `trst_push_pull`, or OpenOCD aborts with `interface can't tri-state 'nSRST'`.
> 4. **Always set `FW_TRANSPORT` BEFORE `-f openocd_fluxwhisper_interface.cfg`** (OpenOCD forbids calling `transport select` twice), and ensure **`OE=on`** first!

```bash
# --- SWD Mode (Default, drives ADBUS7=1) ---
python3 scripts/fluxwhisper.py swd --target target/stm32f4x.cfg --speed 4000

# Flash ELF/HEX/BIN over SWD and reset-run (Artery AT32 uses openocd-at32):
python3 scripts/fluxwhisper.py swd \
  --target target/at32f435xx.cfg --speed 10000 --flash build/app.elf --reset

# --- Switch to JTAG Mode (drives ADBUS7=0) ---
python3 scripts/fluxwhisper.py swd --jtag --target target/stm32f4x.cfg --speed 2000

# JTAG with hardware nTRST + nSRST wired:
python3 scripts/fluxwhisper.py swd --jtag --srst --trst --target target/stm32f4x.cfg --reset

# Arbitrary OpenOCD TCL command (e.g., inspect JTAG scan chain or read memory):
python3 scripts/fluxwhisper.py swd --jtag --target target/stm32f4x.cfg --cmd "init; scan_chain; shutdown"
```
See [references/hardware_and_openocd.md](./references/hardware_and_openocd.md) for raw OpenOCD CLI syntax, udev permissions, and troubleshooting matrix.

### 4. FT4232H Channel C: Direct Target GPIO Read/Write (`OUT0..3` & `IN0..3`)

Channel C (`if02`) is a dedicated **8-bit level-shifted GPIO port** connected to the target (uses FT4232H **Async Bit-Bang mode**, NOT MPSSE; opening it detaches `ftdi_sio` ONLY on `if02`, leaving Channel B UART and Channel D 6 Mbps control completely unaffected):
- **`OUT0..OUT3`** = `CDBUS0..3` (bits `0..3`, fixed output, latch persists across CLI calls)
- **`IN0..IN3`** = `CDBUS4..7` (bits `4..7`, fixed input)
- Remember: **`OE` must be ON** (`attach --oe`) for Channel C pins to connect through the level shifter to the target!

```bash
# Read all 4 inputs (in0..in3) and current output latch (out0..out3):
python3 scripts/fluxwhisper.py gpio read

# Set individual outputs (read-modify-write preserves untouched OUT pins):
python3 scripts/fluxwhisper.py gpio set out0=1 out2=0

# Or set all 4 outputs at once via 4-bit mask (bit0=OUT0 .. bit3=OUT3):
python3 scripts/fluxwhisper.py gpio set --mask 0x05

# Pulse an output pin (e.g., hold BOOT0 or press target button for 200 ms):
python3 scripts/fluxwhisper.py gpio pulse out0 --level 1 --ms 200

# Wait until a target signal on IN0..IN3 transitions to expected logic level:
python3 scripts/fluxwhisper.py gpio wait in0 --level 0 --timeout 5.0
```
Common Agent pattern — **Enter STM32/AT32 Bootloader automatically**: set `OUT0=1` (wired to target `BOOT0`), then run `pwr 2 cycle` or `swd --reset`, flash/test, then restore `OUT0=0`!

### 5. FT4232H Channel B: Non-Interactive Target Debug UART
Never open interactive terminals (`minicom`/`screen`). Use `uart`:
```bash
# Capture target boot log for 3 seconds:
python3 scripts/fluxwhisper.py uart --baud 115200 --duration 3.0

# Wait for a specific log line / shell prompt (up to 10s):
python3 scripts/fluxwhisper.py uart --baud 115200 --duration 10.0 --until "Init complete"

# Send a CLI command to target and read reply:
python3 scripts/fluxwhisper.py uart --baud 115200 --send "status\r\n" --duration 1.5
```

### 6. Dual-Channel External Power, Protection & Energy (`CH1` / `CH2`)
```bash
# Set protection BEFORE turning power on (e.g., 1.5A OCP, 15V OVP):
python3 scripts/fluxwhisper.py pwr 2 prot --ocp 1500 --ovp 15000 --blank-ms 5

# Enable CH2 (LED D6 mirrors CH2), read live V/I/P + mWh/mAh:
python3 scripts/fluxwhisper.py pwr 2 on
python3 scripts/fluxwhisper.py meas --ch all --energy

# Power-cycle CH2 (off 500 ms after VOUT drops < 0.5V):
python3 scripts/fluxwhisper.py pwr 2 cycle --off-ms 500 --wait-drop

# Clear latched faults / shut off all outputs:
python3 scripts/fluxwhisper.py pwr all clear
python3 scripts/fluxwhisper.py detach --all
```

### 7. High-Speed Synchronous Waveform Capture & Zero Calibration
```bash
# Capture CH2 turn-on transient (20 kSPS, 20000 pts, 20% pre-trigger, auto-triggers CH2 ON):
python3 scripts/fluxwhisper.py wave \
  --ch 2 --rate 20000 --samples 20000 --pre 20 --trig on2 \
  --csv ch2_inrush.csv --plot ch2_inrush.png

# Zero-current calibration (run with CH1/CH2 OFF) & INA241A3 REF1 config:
python3 scripts/fluxwhisper.py cal
python3 scripts/fluxwhisper.py cal --zero all --save
python3 scripts/fluxwhisper.py cal --ina-ref1 1800 --save   # For PCB rev with REF1=1.8V
```

---

## Reference Documentation

- **Full Channel D 6 Mbps Protocol, Binary Wave Frame & Error Codes**: [references/protocol.md](./references/protocol.md)
- **FT4232H Deep-Dive, SWD/JTAG Switching Matrix, Channel C GPIO Hardware & LED/KEY1 Reference**: [references/hardware_and_openocd.md](./references/hardware_and_openocd.md)
