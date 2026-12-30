# FluxWhisperV2 FT4232H Hardware Architecture, SWD/JTAG Switching, Channel C GPIO & OpenOCD Recipes

## 1. FT4232H 4-Channel USB Topology

FluxWhisperV2 enumerates as a single FTDI FT4232H composite USB device using standard FTDI `VID=0x0403`, `PID=0x6011`. Because it shares the default FTDI VID/PID, **every production FluxWhisper board is uniquely identified by its USB serial number prefix `FLUX*`** (e.g. `FLUXBN34T9`), plus active 6 Mbps `sys.ping` verification on Channel D (`if03`) for blank-EEPROM bring-up boards:

| USB Interface | FTDI Index | Channel | Mode | Hardware Role | Level-Shifter `OE` Required? |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `if00` (`0`) | `1` | **Channel A** | MPSSE (`libusb`) | Target **SWD / JTAG** (`BL1551B` + `330 Ω` + `74LXC8T245`) | **Yes** (`OE=on`) |
| `if01` (`1`) | `2` | **Channel B** | UART (`ftdi_sio`) | Target **Debug UART** (`74LXC8T245`) | **Yes** (`OE=on`) |
| `if02` (`2`) | `3` | **Channel C** | **Async Bit-Bang** (`libusb`) | Target **8-bit GPIO** (`OUT0..3` = bits 0..3, `IN0..3` = bits 4..7) | **Yes** (`OE=on`) |
| `if03` (`3`) | `4` | **Channel D** | UART (`ftdi_sio`, **6 Mbps fixed**) | Internal **AT32F435 Control & Waveform UART7** | No (internal) |

> **Linux Kernel Driver Coexistence**:
> When OpenOCD claims `if00` (Channel A) or `fluxwhisper.py gpio` claims `if02` (Channel C) via `libusb`, Linux detaches `ftdi_sio` **only on that specific interface**. Channel B (`if01` target UART) and Channel D (`if03` 6 Mbps control) stay bound as `/dev/ttyUSB*` and work simultaneously!

### 1.1 Distinguishing Channel B (Target UART) vs Channel D (MCU Control) — Zero Mix-Ups

Because Channel A (`if00`) and Channel C (`if02`) are used as raw USB (`libusb`) interfaces, a host often shows **only two serial ports** per FluxWhisper board. Raw `/dev/ttyUSB*` or `COMx` numbering is NOT stable across re-plugs or multi-device setups. Use this two-layer rule:

| Check Layer | Channel B — Target Debug UART | Channel D — AT32F435 Control & Waveform |
| :--- | :--- | :--- |
| **Linux `/dev/serial/by-id`** | `usb-DataFlux_FluxWhisper_<SN>-if01-port0` | `usb-DataFlux_FluxWhisper_<SN>-if03-port0` |
| **USB Location / Interface** | Interface `1` (`:1.1`, Windows serial suffix `B`) | Interface `3` (`:1.3`, Windows serial suffix `D`) |
| **Baud Rate** | Target-defined (usually `115200 8N1`) | **Fixed `6,000,000 bps` (6 Mbps), 8N1** |
| **Active Handshake (`sys.ping\r\n` @ 6 Mbps)** | No valid FluxWhisper JSON reply | Immediately replies `{"ok":true,"cmd":"sys.ping","data":{"pong":true,...}}` |
| **Affected by `OE`?** | **Yes** (`OE=off` isolates target TX/RX) | **No** (internal PCB trace to AT32F435 `UART7`) |

- Running `python3 scripts/fluxwhisper.py list` automatically performs both USB interface matching AND a live `6 Mbps sys.ping` verification on Channel D (and falls back to active probing across candidate ports if running inside a container/WSL where USB interface metadata is hidden).
- `fluxwhisper.py` also enforces cross-guards: passing Channel B to `--port` or Channel D to `uart --uart-port` immediately raises an explicit error pointing to the correct port.

---

## 2. Channel A: SWD vs JTAG Hardware Switching Guide

### 2.1 Pinout & Polarity (`ADBUS0..7`)

| FT4232H Pin | Bit Mask | Signal | Direction | SWD Mode (`ADBUS7=1`) | JTAG Mode (`ADBUS7=0`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `ADBUS0` | `0x0001` | `TCK / SWCLK` | OUT | `SWCLK` | `TCK` |
| `ADBUS1` | `0x0002` | `TDI` | OUT | Drives `SWDIO` via `BL1551B` + `330 Ω` | `TDI` |
| `ADBUS2` | `0x0004` | `TDO / SWDIO` | IN | Reads `SWDIO` | `TDO` |
| `ADBUS3` | `0x0008` | `TMS` | OUT | Idled HIGH (`1`) | `TMS` |
| `ADBUS4` | `0x0010` | `SYSRST` | OUT | Inverting NMOS `Q1`: `1`=pull `NRST` LOW, `0`=release | Same |
| `ADBUS5` | `0x0020` | `ARM_NTRST` | OUT | Unused (`0`=released) | Inverting NMOS `Q2`: `1`=pull `nTRST` LOW, `0`=release |
| `ADBUS6` | `0x0040` | Reserved | IN | — | — |
| `ADBUS7` | `0x0080` | `SWD_JTAG_SEL` | OUT | **`1` (HIGH)** -> `BL1551B` selects SWD | **`0` (LOW)** -> `BL1551B` selects JTAG |

### 2.2 How OpenOCD Switches Between SWD and JTAG

OpenOCD's `ftdi` adapter driver has a built-in convention:
- When a signal is defined with the exact name **`SWD_EN`** (`ftdi layout_signal SWD_EN -data 0x0080`):
  - Selecting **`transport select swd`** automatically drives `SWD_EN` (`ADBUS7`) **HIGH (`1`)**, enabling the `BL1551B` SWD path (`ADBUS1 --[330 Ω]--> SWDIO <-- ADBUS2`).
  - Selecting **`transport select jtag`** keeps `SWD_EN` (`ADBUS7`) **LOW (`0`)**, switching `BL1551B` to 4-wire JTAG (`TCK`/`TDI`/`TDO`/`TMS`).
- **Direction mask `0x00bb`** (`1011_1011b`) configures bits `0,1,3,4,5,7` as outputs and bits `2,6` as inputs; initial value **`0x0008`** keeps `TMS=1`, `SYSRST=0` (released), `ARM_NTRST=0` (released), and `SWD_JTAG_SEL=0`.

### 2.3 Ready-to-Use SWD & JTAG Commands

Always turn `OE` ON first (`python3 scripts/fluxwhisper.py attach --rail auto --oe`).

```bash
# 1) SWD via wrapper script (default transport = swd -> ADBUS7=1)
python3 scripts/fluxwhisper.py swd --target target/stm32f4x.cfg --speed 4000
python3 scripts/fluxwhisper.py swd --target target/at32f435xx.cfg --speed 10000 --flash app.elf --reset

# 2) JTAG via wrapper script (--jtag -> sets FW_TRANSPORT=jtag -> ADBUS7=0)
python3 scripts/fluxwhisper.py swd --jtag --target target/stm32f4x.cfg --speed 2000
python3 scripts/fluxwhisper.py swd --jtag --srst --trst --target target/stm32f4x.cfg --cmd "init; scan_chain; shutdown"

# 3) Direct OpenOCD CLI (SWD)
openocd \
  -c "set FW_TRANSPORT swd; set SWD_SPEED 4000" \
  -f scripts/openocd_fluxwhisper_interface.cfg \
  -f target/stm32f4x.cfg \
  -c "catch { cortex_m reset_config sysresetreq }" \
  -c "init; reset halt; flash probe 0; reset run; shutdown"

# 4) Direct OpenOCD CLI (JTAG)
openocd \
  -c "set FW_TRANSPORT jtag; set SWD_SPEED 2000" \
  -f scripts/openocd_fluxwhisper_interface.cfg \
  -f target/stm32f4x.cfg \
  -c "init; scan_chain; targets; shutdown"
```

### 2.4 SWD / JTAG Troubleshooting Matrix (Common Agent Pitfalls)

| Symptom / Error | Root Cause | Fix |
| :--- | :--- | :--- |
| `DPIDR 0x00000000`, `all zeroes`, `all ones`, or `SWD ACK FAULT` | Level-shifter `OE` is still OFF, or `rail` does not match target voltage | Run `fluxwhisper.py attach --rail auto --oe` and confirm `oe: true` and `vport_mv` matches target. |
| `Error: interface can't tri-state 'nSRST'` | `reset_config srst_only` used without `srst_push_pull` | FluxWhisper `Q1`/`Q2` are external inverting NMOS driven push-pull: MUST pass `srst_push_pull` (already handled by `openocd_fluxwhisper_interface.cfg` + `--srst`). |
| `Error: transport 'swd' was already selected` | Target script or CLI called `transport select` after interface script | Set `-c "set FW_TRANSPORT swd"` (or `jtag`) **BEFORE** `-f openocd_fluxwhisper_interface.cfg`, and never call `transport select` a second time. |
| SWD works but JTAG finds no TAP (or vice versa) | Wrong `SWD_EN` polarity (`-ndata` instead of `-data`) or `ADBUS7` missing from direction mask | Verify `ftdi layout_init 0x0008 0x00bb` and `ftdi layout_signal SWD_EN -data 0x0080`. |
| Target resets continuously when OpenOCD opens | `nSRST` defined with `-ndata` instead of `-data` | Because `Q1` is inverting, `1` asserts reset and `0` releases reset -> MUST use `-data 0x0010` and `0` in `layout_init`. |
| `invalid command name "cortex_m"` on RISC-V/FPGA JTAG | Unconditional `cortex_m reset_config sysresetreq` | Wrap with `catch { cortex_m reset_config sysresetreq }` (already handled by `fluxwhisper.py swd`). |
| `LIBUSB_ERROR_ACCESS` on Linux | Missing udev permissions for `0403:6011` | Add udev rule: `SUBSYSTEM=="usb", ATTR{idVendor}=="0403", ATTR{idProduct}=="6011", MODE="0666"`, then `sudo udevadm control --reload-rules && sudo udevadm trigger`. |
| `AT32F435` flash driver missing in stock OpenOCD | Upstream OpenOCD lacks `at32f435xx` flash bank | Use Artery's OpenOCD build (`openocd-at32`, auto-selected by `fluxwhisper.py swd` when target contains `at32`). |
| `probe-rs` / `pyOCD` cannot find probe | They do not support custom FT4232H `BL1551B` `ADBUS7` SWD mux | Always use OpenOCD (`ftdi` driver) with `openocd_fluxwhisper_interface.cfg`. |

---

## 3. Channel C: 8-Bit Target GPIO (`OUT0..3` & `IN0..3`)

### 3.1 Pinout & Electrical Rules (`CDBUS0..7`)

On FT4232H, **Channel C (`if02`, FTDI index `3`)** does **NOT** have an MPSSE engine (only Channels A and B have MPSSE), so it MUST be driven in **Asynchronous Bit-Bang Mode** (`SIO_SET_BITMODE`, mode `0x01`):

| FT4232H Pin | Bit | Bit Mask | FluxWhisper Name | Fixed Direction | Notes |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `CDBUS0` | bit 0 | `0x01` | **`OUT0`** | **OUTPUT** | Driven to target via level shifter (`OE=on` required) |
| `CDBUS1` | bit 1 | `0x02` | **`OUT1`** | **OUTPUT** | Driven to target via level shifter (`OE=on` required) |
| `CDBUS2` | bit 2 | `0x04` | **`OUT2`** | **OUTPUT** | Driven to target via level shifter (`OE=on` required) |
| `CDBUS3` | bit 3 | `0x08` | **`OUT3`** | **OUTPUT** | Driven to target via level shifter (`OE=on` required) |
| `CDBUS4` | bit 4 | `0x10` | **`IN0`** | **INPUT** | Reads target logic level via level shifter (`OE=on` required) |
| `CDBUS5` | bit 5 | `0x20` | **`IN1`** | **INPUT** | Reads target logic level via level shifter (`OE=on` required) |
| `CDBUS6` | bit 6 | `0x40` | **`IN2`** | **INPUT** | Reads target logic level via level shifter (`OE=on` required) |
| `CDBUS7` | bit 7 | `0x80` | **`IN3`** | **INPUT** | Reads target logic level via level shifter (`OE=on` required) |

- **Fixed Direction Mask**: Always **`0x0F`** (`bits 0..3 = OUT`, `bits 4..7 = IN`) to match the hardware level-shifter directions. Never set bits `4..7` as outputs!
- **Output Latch Persistence**: `fluxwhisper.py gpio` keeps `ftdi_sio` detached from `if02` and uses `SIO_READ_PINS` (`0x0C`) for read-modify-write, so `OUT0..3` retain their logic levels cleanly across separate CLI calls.
- **USB Backends Supported**: `fluxwhisper.py gpio` automatically tries `pyusb` (`pip install pyusb`) → `libftdi1` (`ctypes`, built-in on many Linux systems) → `pyftdi`.

### 3.2 Low-Level FTDI USB Protocol (For Custom Scripts)
- USB Interface `2` (`if02`), FTDI `wIndex = 3` (1-based Channel C)
- Enable Async Bit-Bang: `ctrl_transfer(0x40, 0x0B, (0x01 << 8) | 0x0F, 3, None)`
- Write `OUT0..3`: Bulk OUT (`ep_out`) write 1 byte `val & 0x0F`
- Read all 8 live pins: `pins = ctrl_transfer(0xC0, 0x0C, 0, 3, 1)[0]` → `OUT0..3 = pins & 0x0F`, `IN0..3 = (pins >> 4) & 0x0F`

---

## 4. Physical Controls & Visual Indicators

### Slide Switch `SW2` (4 Positions)
- `AUTO`: Software selects `VCC_PORT` (`1.8V`, `3.3V`, `5.0V`, or `OFF`) via TPS22917 load switches with Break-Before-Make discharge.
- `1.8V` / `3.3V` / `5.0V`: Hardware hard-wires `VCC_PORT` to that rail. Moving `SW2` immediately cuts `OE` for safety.

### RGB LED `LED1` & Power LED `D6`
- **Base Color**: **Red** = `5.0V`, **Green** = `3.3V`, **Blue** = `1.8V`, **White** = `AUTO` waiting / no target detected.
- **Blink Patterns**:
  - **Solid ON**: Rail ready and `OE = ON`.
  - **1 Hz Slow Blink**: Rail ready with `OE = OFF` (safe standby), or `AUTO` waiting for target.
  - **5 Hz Fast Blink**: Fault latched (OCP / OVP / `VTref` guard / `VCC_PORT` out-of-window) OR **manual `SW2` rail does not match detected target interface level** (`level_mismatch` in `sys.status.faults[]`; auto-clears once `SW2` matches target or target is unplugged).
  - **4 Hz Blink (3 s)**: `KEY1` short-press target voltage hint in manual `SW2` mode (purple fast blink = invalid/conflict).
  - **White 3-Pulse Flash (0.6 s)**: `KEY1` long-press emergency all-off confirmation.
- **LED `D6`**: Strictly mirrors `CH2` external power output (`EXT_EN2`).

### Pushbutton `KEY1` (`SW3`)
- **Short Press (`< 1.2 s`)**: Re-senses target logic level (`VTref`/`SWDIO`/`UART_RX`) regardless of `SW2`: applies rail in `AUTO`, or blinks detected rail color for 3 s in manual mode.
- **Long Press (`≥ 1.2 s`, fires while held)**: Hardware emergency stop — aborts waveform capture and shuts off `CH1`, `CH2`, `D6`, `OE`, and `VCC_AUTO`.
