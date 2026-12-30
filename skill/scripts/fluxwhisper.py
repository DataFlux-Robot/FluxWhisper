#!/usr/bin/env python3
"""FluxWhisperV2 Unified Control, Power, Waveform, UART, GPIO & SWD/JTAG CLI / Library.

Designed for both humans and AI agents.
Dependencies:
  - pyserial (`pip install pyserial`) — required for Channel D control & Channel B UART
  - pyusb (`pip install pyusb`) OR system `libftdi1` OR `pyftdi` — for Channel C GPIO
  - matplotlib (optional, only required for `wave --plot`)
"""

from __future__ import annotations

import argparse
import csv
import ctypes
import ctypes.util
import glob
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

try:
    import serial
    import serial.tools.list_ports as list_ports
except ImportError:
    print(
        json.dumps(
            {
                "ok": False,
                "err": "MISSING_DEPENDENCY",
                "msg": "pyserial is not installed.",
                "hint": "Install it with: pip install pyserial",
            },
            ensure_ascii=False,
        ),
        file=sys.stderr,
    )
    sys.exit(2)


CONTROL_BAUD = 6_000_000
FT4232H_VID = 0x0403
FT4232H_PID = 0x6011
FLUX_SERIAL_PREFIX = "FLUX"
CH_C_USB_IFACE = 2      # 0-based USB interface index for Channel C (if02)
CH_C_FTDI_INDEX = 3     # 1-based FTDI channel index (A=1, B=2, C=3, D=4)
CH_C_DIR_MASK = 0x0F    # Fixed hardware direction: bits 0..3 = OUT0..3, bits 4..7 = IN0..3
FTDI_BITMODE_BITBANG = 0x01

SCRIPT_DIR = Path(__file__).resolve().parent
DEFAULT_OPENOCD_IFACE_CFG = SCRIPT_DIR / "openocd_fluxwhisper_interface.cfg"


# ---------------------------------------------------------------------------
# Device Discovery & Channel B vs Channel D Disambiguation
# ---------------------------------------------------------------------------


@dataclass
class FluxWhisperDevice:
    serial: str
    product: str = "FluxWhisper"
    ports: Dict[int, str] = field(default_factory=dict)       # interface idx 0..3 -> preferred path
    real_ports: Dict[int, str] = field(default_factory=dict)  # interface idx 0..3 -> resolved /dev/ttyUSB* or COMx
    unindexed_ports: List[str] = field(default_factory=list)
    verified_control: bool = False
    fw_ver: Optional[str] = None

    @property
    def is_flux_serial(self) -> bool:
        return self.serial.upper().startswith(FLUX_SERIAL_PREFIX)

    @property
    def uart_port(self) -> Optional[str]:
        return self.ports.get(1)  # Channel B (if01) = Target Debug UART

    @property
    def control_port(self) -> Optional[str]:
        return self.ports.get(3)  # Channel D (if03) = AT32F435 Control @ 6 Mbps

    def to_dict(self) -> Dict[str, Any]:
        d: Dict[str, Any] = {
            "serial": self.serial,
            "is_flux_serial": self.is_flux_serial,
            "product": self.product,
            "channel_a_swd_jtag": "ftdi://0403:6011/1 (USB if00, MPSSE via OpenOCD ftdi driver)",
            "channel_b_target_uart": {
                "port": self.uart_port,
                "real_device": self.real_ports.get(1),
                "default_baud": 115200,
                "role": "Target debug UART passthrough (requires OE=on). NEVER send FluxWhisper control commands here.",
            },
            "channel_c_gpio": (
                "ftdi://0403:6011/3 (USB if02, Async Bit-Bang dir_mask=0x0F: "
                "OUT0..3=bits 0..3, IN0..3=bits 4..7; requires OE=on)"
            ),
            "channel_d_control": {
                "port": self.control_port,
                "real_device": self.real_ports.get(3),
                "baud": CONTROL_BAUD,
                "verified_mcu_ping": self.verified_control,
                "fw_ver": self.fw_ver,
                "role": "FluxWhisper internal AT32F435 control & waveform channel (fixed 6 Mbps NDJSON). NEVER use as target UART.",
            },
        }
        if not self.is_flux_serial:
            d["eeprom_hint"] = (
                "FT4232H serial does not start with 'FLUX' (blank/unprogrammed EEPROM); "
                "matched via 6 Mbps MCU handshake. Program FT4232H EEPROM serial with 'FLUX...' prefix."
            )
        return d


def _linux_by_id_map() -> Dict[str, str]:
    """Map resolved /dev/ttyUSB* path -> stable /dev/serial/by-id/* path on Linux."""
    mapping: Dict[str, str] = {}
    if not sys.platform.startswith("linux"):
        return mapping
    for link in sorted(glob.glob("/dev/serial/by-id/*")):
        try:
            real = os.path.realpath(link)
            mapping[real] = link
        except OSError:
            pass
    return mapping


def _extract_iface_index(port_info: Any, by_id_path: Optional[str]) -> Optional[int]:
    if by_id_path:
        m = re.search(r"-if0([0-3])", by_id_path)
        if m:
            return int(m.group(1))
    loc = getattr(port_info, "location", None) or ""
    m = re.search(r":\d+\.([0-3])$", loc)
    if m:
        return int(m.group(1))
    iface = getattr(port_info, "interface", None) or ""
    m = re.search(r"([0-3])$", str(iface))
    if m:
        return int(m.group(1))
    return None


def probe_control_port(port: str, timeout: float = 0.25) -> Tuple[bool, Optional[str]]:
    """Actively verify whether `port` is FluxWhisper Channel D (AT32F435 @ 6 Mbps).

    Returns (is_control_port, fw_ver_or_none).
    Channel D ALWAYS responds to `sys.ping` at 6,000,000 bps with JSON `{"ok":true,"cmd":"sys.ping",...}`.
    Channel B (target UART) will NOT answer this handshake.
    """
    try:
        with serial.Serial(port, CONTROL_BAUD, timeout=timeout) as s:
            s.reset_input_buffer()
            s.write(b"sys.ping\r\n")
            s.flush()
            line = s.readline().decode("utf-8", errors="ignore").strip()
            if not line.startswith("{"):
                return False, None
            resp = json.loads(line)
            if not (resp.get("ok") is True and resp.get("cmd") == "sys.ping" and resp.get("data", {}).get("pong") is True):
                return False, None
            # Quick optional fw_ver query
            s.write(b"sys.info\r\n")
            s.flush()
            info_line = s.readline().decode("utf-8", errors="ignore").strip()
            fw_ver = None
            if info_line.startswith("{"):
                info_resp = json.loads(info_line)
                fw_ver = info_resp.get("data", {}).get("fw_ver")
            return True, fw_ver
    except Exception:
        return False, None


def discover_devices(verify: bool = False) -> List[FluxWhisperDevice]:
    """Find all connected FluxWhisperV2 boards across Linux, macOS, and Windows.

    When `verify=True` (or when OS USB interface indices are unavailable, e.g. inside containers/WSL),
    actively probes candidate ports at 6 Mbps with `sys.ping` to definitively separate
    Channel D (AT32F435 control) from Channel B (target debug UART).
    """
    by_id = _linux_by_id_map()
    grouped: Dict[str, FluxWhisperDevice] = {}

    for p in list_ports.comports():
        prod = (p.product or "") + " " + (p.description or "")
        real_dev = os.path.realpath(p.device) if sys.platform.startswith("linux") else p.device
        by_id_path = by_id.get(real_dev)
        is_ft4232 = (p.vid == FT4232H_VID and p.pid == FT4232H_PID)
        is_named = "fluxwhisper" in prod.lower() or "fluxwhisper" in (by_id_path or "").lower()
        if not (is_ft4232 or is_named):
            continue

        # Normalize FTDI serial (Windows often appends channel letter A/B/C/D)
        raw_sn = p.serial_number or "UNKNOWN"
        base_sn = raw_sn
        win_ch_idx: Optional[int] = None
        if len(raw_sn) > 4 and raw_sn[-1] in ("A", "B", "C", "D") and sys.platform.startswith("win"):
            base_sn = raw_sn[:-1]
            win_ch_idx = ord(raw_sn[-1]) - ord("A")

        dev_path = by_id_path if by_id_path else p.device
        idx = win_ch_idx if win_ch_idx is not None else _extract_iface_index(p, by_id_path)

        if base_sn not in grouped:
            grouped[base_sn] = FluxWhisperDevice(serial=base_sn, product=p.product or "FluxWhisper")
        dev = grouped[base_sn]
        if idx is not None:
            dev.ports[idx] = dev_path
            dev.real_ports[idx] = real_dev
        else:
            dev.unindexed_ports.append(dev_path)

    # Disambiguate unindexed ports (or verify indexed Channel D) via active 6 Mbps `sys.ping`
    all_devs = list(grouped.values())
    flux_devs = [d for d in all_devs if d.is_flux_serial]
    non_flux_devs = [d for d in all_devs if not d.is_flux_serial]

    # Production FluxWhisper boards are uniquely identified by FT4232H (0403:6011) + `FLUX*` serial.
    # For non-FLUX FT4232H devices (e.g. blank-EEPROM bring-up boards vs unrelated FT4232H dongles),
    # ONLY accept them if they pass the 6 Mbps FluxWhisper AT32F435 `sys.ping` handshake!
    accepted: List[FluxWhisperDevice] = []
    for dev in flux_devs:
        if dev.unindexed_ports and 3 not in dev.ports:
            candidates = sorted(dev.unindexed_ports)
            for cand in candidates:
                ok, fw_ver = probe_control_port(cand)
                if ok:
                    dev.ports[3] = cand
                    dev.real_ports[3] = os.path.realpath(cand) if sys.platform.startswith("linux") else cand
                    dev.verified_control = True
                    dev.fw_ver = fw_ver
                    break
            remaining = [c for c in candidates if c != dev.ports.get(3)]
            if remaining and 1 not in dev.ports:
                dev.ports[1] = remaining[0]
                dev.real_ports[1] = os.path.realpath(remaining[0]) if sys.platform.startswith("linux") else remaining[0]
        elif verify and 3 in dev.ports:
            ok, fw_ver = probe_control_port(dev.ports[3])
            dev.verified_control = ok
            dev.fw_ver = fw_ver
        accepted.append(dev)

    # Probe non-FLUX FT4232H candidates via 6 Mbps `sys.ping` so unrelated FT4232H adapters are ignored
    # while blank-EEPROM FluxWhisper boards are still safely discovered.
    for dev in non_flux_devs:
        ctrl_cand = dev.ports.get(3)
        if ctrl_cand:
            ok, fw_ver = probe_control_port(ctrl_cand)
            if ok:
                dev.verified_control = True
                dev.fw_ver = fw_ver
                accepted.append(dev)
        elif dev.unindexed_ports:
            candidates = sorted(dev.unindexed_ports)
            for cand in candidates:
                ok, fw_ver = probe_control_port(cand)
                if ok:
                    dev.ports[3] = cand
                    dev.real_ports[3] = os.path.realpath(cand) if sys.platform.startswith("linux") else cand
                    dev.verified_control = True
                    dev.fw_ver = fw_ver
                    remaining = [c for c in candidates if c != cand]
                    if remaining and 1 not in dev.ports:
                        dev.ports[1] = remaining[0]
                        dev.real_ports[1] = os.path.realpath(remaining[0]) if sys.platform.startswith("linux") else remaining[0]
                    accepted.append(dev)
                    break

    accepted.sort(key=lambda d: (0 if d.is_flux_serial else 1, d.serial))
    return accepted


def _same_device_path(a: Optional[str], b: Optional[str]) -> bool:
    if not a or not b:
        return False
    if a == b:
        return True
    try:
        return os.path.realpath(a) == os.path.realpath(b)
    except OSError:
        return False


def resolve_device(port_override: Optional[str] = None, serial_filter: Optional[str] = None) -> Tuple[Optional[FluxWhisperDevice], Optional[str]]:
    """Resolve target FluxWhisper device and Channel D control port, guarding against Channel B mix-ups."""
    devices = discover_devices(verify=False)

    if port_override:
        # Guard: catch accidental Channel B (if01) passed as Channel D control port
        for d in devices:
            if _same_device_path(port_override, d.uart_port) or _same_device_path(port_override, d.real_ports.get(1)):
                raise RuntimeError(
                    f"Port '{port_override}' is Channel B (Target Debug UART), NOT Channel D (AT32F435 6 Mbps Control). "
                    f"Use Channel D instead: '{d.control_port}'."
                )
        matched = next(
            (d for d in devices if _same_device_path(port_override, d.control_port) or _same_device_path(port_override, d.real_ports.get(3))),
            None,
        )
        return matched, port_override

    if serial_filter:
        matches = [d for d in devices if serial_filter.lower() in d.serial.lower()]
        if not matches:
            raise RuntimeError(f"No FluxWhisper device matching serial '{serial_filter}' found.")
        return matches[0], matches[0].control_port

    if not devices:
        raise RuntimeError("No FluxWhisperV2 device found (VID=0x0403 PID=0x6011). Check USB connection.")
    if len(devices) > 1:
        sns = [d.serial for d in devices]
        raise RuntimeError(f"Multiple FluxWhisper devices detected ({sns}). Specify --serial <SN> or --port <DEV>.")
    return devices[0], devices[0].control_port


# ---------------------------------------------------------------------------
# Protocol Client & Binary Waveform Decoder
# ---------------------------------------------------------------------------


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


class FluxWhisperError(RuntimeError):
    def __init__(self, resp: Dict[str, Any]):
        self.resp = resp
        msg = f"{resp.get('err', 'ERROR')}: {resp.get('msg', 'command failed')}"
        if resp.get("hint"):
            msg += f" (hint: {resp['hint']})"
        super().__init__(msg)


class FluxWhisperClient:
    """Single-session client for FluxWhisperV2 Channel D (fixed 6 Mbps NDJSON)."""

    def __init__(self, port: str, baud: int = CONTROL_BAUD, timeout: float = 2.0):
        self.port = port
        self.baud = baud
        self.timeout = timeout
        self._ser: Optional[serial.Serial] = None

    def open(self) -> "FluxWhisperClient":
        self._ser = serial.Serial(self.port, self.baud, timeout=self.timeout)
        self._ser.reset_input_buffer()
        return self

    def close(self) -> None:
        if self._ser and self._ser.is_open:
            self._ser.close()
        self._ser = None

    def __enter__(self) -> "FluxWhisperClient":
        return self.open()

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def send(self, command: str, check: bool = True, timeout: Optional[float] = None) -> Dict[str, Any]:
        assert self._ser is not None, "Client not opened"
        old_timeout = self._ser.timeout
        if timeout is not None:
            self._ser.timeout = timeout
        try:
            self._ser.reset_input_buffer()
            self._ser.write((command.strip() + "\r\n").encode("utf-8"))
            self._ser.flush()
            raw = self._ser.readline()
            if not raw:
                raise TimeoutError(
                    f"No response to '{command}' on {self.port} @ {self.baud} bps. "
                    "Verify this is Channel D (if03, AT32F435 control) and NOT Channel B (if01, target UART); "
                    "run `fluxwhisper.py list` to confirm ports."
                )
            line = raw.decode("utf-8", errors="replace").strip()
            resp = json.loads(line)
            if check and not resp.get("ok", False):
                raise FluxWhisperError(resp)
            return resp
        finally:
            self._ser.timeout = old_timeout

    def read_wave_binary(self, timeout: float = 15.0) -> Tuple[Dict[str, Any], bytes]:
        """Execute `wave.read`, return (parsed_header_dict, raw_frame_bytes)."""
        assert self._ser is not None, "Client not opened"
        old_timeout = self._ser.timeout
        self._ser.timeout = timeout
        try:
            self._ser.reset_input_buffer()
            self._ser.write(b"wave.read\r\n")
            self._ser.flush()
            hdr_line = self._ser.readline()
            if not hdr_line:
                raise TimeoutError("Timed out waiting for wave.read JSON header")
            resp = json.loads(hdr_line.decode("utf-8", errors="replace").strip())
            if not resp.get("ok", False):
                raise FluxWhisperError(resp)
            bin_bytes = int(resp["data"]["bin_bytes"])

            buf = bytearray()
            deadline = time.monotonic() + timeout
            while len(buf) < bin_bytes:
                remaining = bin_bytes - len(buf)
                chunk = self._ser.read(min(remaining, 65536))
                if chunk:
                    buf.extend(chunk)
                elif time.monotonic() > deadline:
                    raise TimeoutError(f"wave.read truncated: got {len(buf)}/{bin_bytes} bytes")
            frame = bytes(buf)
            meta = parse_wave_frame(frame)
            return meta, frame
        finally:
            self._ser.timeout = old_timeout


def parse_wave_frame(frame: bytes) -> Dict[str, Any]:
    """Verify magic & CRC16-CCITT and unpack binary wave frame into physical arrays."""
    if len(frame) < 30:
        raise ValueError(f"Wave frame too short ({len(frame)} bytes)")

    magic, version, ch_mask, rate_hz, count, trig_idx, vref_mv, flags, v_uv, i_ua = struct.unpack_from(
        "<HBBIIIHHII", frame, 0
    )
    if magic != 0x55AA:
        raise ValueError(f"Bad wave frame magic: 0x{magic:04X} (expected 0x55AA)")
    if version != 0x01:
        raise ValueError(f"Unsupported wave frame version: {version}")

    rx_crc = struct.unpack_from("<H", frame, len(frame) - 2)[0]
    calc_crc = crc16_ccitt(frame[:-2])
    if rx_crc != calc_crc:
        raise ValueError(f"Wave CRC16 mismatch: rx=0x{rx_crc:04X}, calc=0x{calc_crc:04X}")

    use_ch1 = bool(ch_mask & 0x01)
    use_ch2 = bool(ch_mask & 0x02)
    use_vin = bool(ch_mask & 0x04)

    if use_ch1 and use_ch2:
        cols = ["vout1_mv", "i1_ma", "vout2_mv", "i2_ma"] + (["vin1_mv", "vin2_mv"] if use_vin else [])
        u16_per_sample = 6 if use_vin else 4
    elif use_ch1:
        cols = ["vout1_mv", "i1_ma"] + (["vin1_mv"] if use_vin else [])
        u16_per_sample = 3 if use_vin else 2
    else:
        cols = ["vout2_mv", "i2_ma"] + (["vin2_mv"] if use_vin else [])
        u16_per_sample = 3 if use_vin else 2

    expected_len = 28 + count * u16_per_sample * 2 + 2
    if len(frame) != expected_len:
        raise ValueError(f"Wave frame length mismatch: got {len(frame)}, expected {expected_len}")

    payload = struct.unpack_from(f"<{count * u16_per_sample}H", frame, 28)
    v_scale_mv = v_uv / 1000.0
    i_scale_ma = i_ua / 1000.0

    series: Dict[str, List[float]] = {c: [] for c in cols}
    t_ms: List[float] = [((k - trig_idx) * 1000.0) / rate_hz for k in range(count)]

    for k in range(count):
        base = k * u16_per_sample
        for ci, col in enumerate(cols):
            raw_val = payload[base + ci]
            if col.endswith("_ma"):
                series[col].append(round(raw_val * i_scale_ma, 3))
            else:
                series[col].append(round(raw_val * v_scale_mv, 3))

    return {
        "magic": f"0x{magic:04X}",
        "version": version,
        "ch_mask": ch_mask,
        "sample_rate_hz": rate_hz,
        "sample_count": count,
        "trigger_index": trig_idx,
        "vref_mv": vref_mv,
        "flags": flags,
        "fault_during_cap": bool(flags & 0x08),
        "v_scale_uv_lsb": v_uv,
        "i_scale_ua_lsb": i_ua,
        "crc16": f"0x{rx_crc:04X}",
        "columns": cols,
        "t_ms": t_ms,
        "series": series,
    }


# ---------------------------------------------------------------------------
# FT4232H Channel C 8-Bit GPIO (Async Bit-Bang: OUT0..3=0..3, IN0..3=4..7)
# ---------------------------------------------------------------------------


class ChannelCGpio:
    """Driver for FluxWhisperV2 FT4232H Channel C GPIO (Async Bit-Bang, dir_mask=0x0F).

    Hardware pin mapping (fixed by level-shifter direction):
      - bits 0..3 (0x0F): OUT0..OUT3 (CDBUS0..3) — OUTPUT
      - bits 4..7 (0xF0): IN0..IN3   (CDBUS4..7) — INPUT

    Backend priority: pyusb -> libftdi1 (ctypes) -> pyftdi.
    Detaches ftdi_sio ONLY on interface 2 (if02), preserving Channel B & Channel D UARTs.
    Output latch persists across separate CLI invocations.
    """

    def __init__(self, serial_filter: Optional[str] = None):
        self.serial_filter = serial_filter
        self.backend: Optional[str] = None
        self._dev: Any = None
        self._ep_out: Any = None
        self._ftdi_lib: Any = None
        self._ftdi_ctx: Any = None
        self._pyftdi_ctrl: Any = None

    def open(self) -> "ChannelCGpio":
        errors: List[str] = []
        for loader in (self._open_pyusb, self._open_libftdi1, self._open_pyftdi):
            try:
                loader()
                return self
            except Exception as exc:
                errors.append(f"{loader.__name__}: {exc}")
        raise RuntimeError(
            "Unable to open FT4232H Channel C GPIO with any backend (pyusb, libftdi1, pyftdi). "
            "Install `pip install pyusb` (and check Linux udev permissions for 0403:6011). "
            f"Details: {'; '.join(errors)}"
        )

    def _open_pyusb(self) -> None:
        import usb.core
        import usb.util

        devs = list(usb.core.find(find_all=True, idVendor=FT4232H_VID, idProduct=FT4232H_PID))
        if not devs:
            raise RuntimeError("FT4232H (0403:6011) not found")

        chosen = None
        if self.serial_filter:
            for d in devs:
                try:
                    sn = usb.util.get_string(d, d.iSerialNumber) or ""
                except Exception:
                    sn = ""
                if self.serial_filter.lower() in sn.lower():
                    chosen = d
                    break
            if chosen is None:
                raise RuntimeError(f"No FT4232H matching serial '{self.serial_filter}'")
        else:
            # Prefer FluxWhisper boards identified by `FLUX*` serial prefix so unrelated FT4232H devices are untouched
            flux_only = []
            for d in devs:
                try:
                    sn = usb.util.get_string(d, d.iSerialNumber) or ""
                except Exception:
                    sn = ""
                if sn.upper().startswith(FLUX_SERIAL_PREFIX):
                    flux_only.append(d)
            pool = flux_only if flux_only else devs
            if len(pool) > 1:
                raise RuntimeError("Multiple FT4232H/FluxWhisper devices found; pass --serial <FLUX...>")
            chosen = pool[0]

        if sys.platform.startswith("linux"):
            try:
                if chosen.is_kernel_driver_active(CH_C_USB_IFACE):
                    chosen.detach_kernel_driver(CH_C_USB_IFACE)
            except NotImplementedError:
                pass

        usb.util.claim_interface(chosen, CH_C_USB_IFACE)
        cfg = chosen.get_active_configuration()
        intf = cfg[(CH_C_USB_IFACE, 0)]
        ep_out = usb.util.find_descriptor(
            intf,
            custom_match=lambda e: usb.util.endpoint_direction(e.bEndpointAddress) == usb.util.ENDPOINT_OUT,
        )
        if ep_out is None:
            usb.util.release_interface(chosen, CH_C_USB_IFACE)
            raise RuntimeError("Bulk OUT endpoint not found on Channel C")

        # Enable Async Bit-Bang (0x01) with fixed dir_mask=0x0F (preserves existing OUT latch)
        chosen.ctrl_transfer(0x40, 0x0B, (FTDI_BITMODE_BITBANG << 8) | CH_C_DIR_MASK, CH_C_FTDI_INDEX, None)
        self._dev = chosen
        self._ep_out = ep_out
        self.backend = "pyusb"

    def _open_libftdi1(self) -> None:
        lib_name = ctypes.util.find_library("ftdi1") or "libftdi1.so.2"
        lib = ctypes.CDLL(lib_name)
        lib.ftdi_new.restype = ctypes.c_void_p
        lib.ftdi_set_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
        lib.ftdi_usb_open_desc.argtypes = [
            ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_char_p
        ]
        lib.ftdi_set_bitmode.argtypes = [ctypes.c_void_p, ctypes.c_ubyte, ctypes.c_ubyte]
        lib.ftdi_read_pins.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_ubyte)]
        lib.ftdi_write_data.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
        lib.ftdi_usb_close.argtypes = [ctypes.c_void_p]
        lib.ftdi_free.argtypes = [ctypes.c_void_p]

        ctx = lib.ftdi_new()
        if not ctx:
            raise RuntimeError("ftdi_new failed")
        # libftdi1 enum ftdi_interface: INTERFACE_C = 3
        if lib.ftdi_set_interface(ctx, CH_C_FTDI_INDEX) != 0:
            lib.ftdi_free(ctx)
            raise RuntimeError("ftdi_set_interface(INTERFACE_C) failed")
        sn_bytes = self.serial_filter.encode("utf-8") if self.serial_filter else None
        rc = lib.ftdi_usb_open_desc(ctx, FT4232H_VID, FT4232H_PID, None, sn_bytes)
        if rc != 0:
            lib.ftdi_free(ctx)
            raise RuntimeError(f"ftdi_usb_open_desc returned {rc}")
        if lib.ftdi_set_bitmode(ctx, CH_C_DIR_MASK, FTDI_BITMODE_BITBANG) != 0:
            lib.ftdi_usb_close(ctx)
            lib.ftdi_free(ctx)
            raise RuntimeError("ftdi_set_bitmode failed")

        self._ftdi_lib = lib
        self._ftdi_ctx = ctx
        self.backend = "libftdi1"

    def _open_pyftdi(self) -> None:
        from pyftdi.gpio import GpioAsyncController

        url = f"ftdi://ftdi:4232h:{self.serial_filter}/3" if self.serial_filter else "ftdi://ftdi:4232h/3"
        ctrl = GpioAsyncController()
        ctrl.configure(url, direction=CH_C_DIR_MASK)
        self._pyftdi_ctrl = ctrl
        self.backend = "pyftdi"

    def close(self) -> None:
        if self.backend == "pyusb" and self._dev is not None:
            import usb.util
            try:
                usb.util.release_interface(self._dev, CH_C_USB_IFACE)
            except Exception:
                pass
            self._dev = None
            self._ep_out = None
        elif self.backend == "libftdi1" and self._ftdi_ctx:
            try:
                self._ftdi_lib.ftdi_usb_close(self._ftdi_ctx)
                self._ftdi_lib.ftdi_free(self._ftdi_ctx)
            except Exception:
                pass
            self._ftdi_ctx = None
        elif self.backend == "pyftdi" and self._pyftdi_ctrl is not None:
            try:
                self._pyftdi_ctrl.close()
            except Exception:
                pass
            self._pyftdi_ctrl = None

    def __enter__(self) -> "ChannelCGpio":
        return self.open()

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def read_raw(self) -> int:
        """Read all 8 live pins: bits 0..3 = OUT0..3, bits 4..7 = IN0..3."""
        if self.backend == "pyusb":
            return int(self._dev.ctrl_transfer(0xC0, 0x0C, 0, CH_C_FTDI_INDEX, 1)[0])
        if self.backend == "libftdi1":
            val = ctypes.c_ubyte(0)
            rc = self._ftdi_lib.ftdi_read_pins(self._ftdi_ctx, ctypes.byref(val))
            if rc != 0:
                raise RuntimeError(f"ftdi_read_pins failed ({rc})")
            return int(val.value)
        if self.backend == "pyftdi":
            return int(self._pyftdi_ctrl.read(peek=True)) & 0xFF
        raise RuntimeError("GPIO not opened")

    def write_out_mask(self, out_mask: int) -> None:
        """Drive OUT0..OUT3 (bits 0..3 only; bits 4..7 are hardware inputs)."""
        byte_val = int(out_mask) & CH_C_DIR_MASK
        if self.backend == "pyusb":
            self._ep_out.write(bytes([byte_val]))
        elif self.backend == "libftdi1":
            rc = self._ftdi_lib.ftdi_write_data(self._ftdi_ctx, bytes([byte_val]), 1)
            if rc != 1:
                raise RuntimeError(f"ftdi_write_data failed ({rc})")
        elif self.backend == "pyftdi":
            self._pyftdi_ctrl.write(byte_val)
        else:
            raise RuntimeError("GPIO not opened")

    @staticmethod
    def decode_pins(raw: int) -> Dict[str, Any]:
        out_bits = raw & 0x0F
        in_bits = (raw >> 4) & 0x0F
        return {
            "raw_hex": f"0x{raw:02X}",
            "out_mask": out_bits,
            "in_mask": in_bits,
            "out": {f"out{i}": (out_bits >> i) & 1 for i in range(4)},
            "in": {f"in{i}": (in_bits >> i) & 1 for i in range(4)},
        }


# ---------------------------------------------------------------------------
# Subcommand Handlers
# ---------------------------------------------------------------------------


def _emit(obj: Any) -> None:
    print(json.dumps(obj, ensure_ascii=False, indent=2))


def cmd_list(args: argparse.Namespace) -> int:
    devices = discover_devices(verify=not args.no_verify)
    _emit(
        {
            "ok": True,
            "count": len(devices),
            "port_disambiguation_note": (
                "Channel D (if03, 6 Mbps) is verified via live `sys.ping` and controls the FluxWhisper MCU; "
                "Channel B (if01) is the target debug UART passthrough. Never swap them."
            ),
            "devices": [d.to_dict() for d in devices],
        }
    )
    return 0


def cmd_raw(args: argparse.Namespace) -> int:
    _, ctrl = resolve_device(args.port, args.serial)
    assert ctrl is not None
    raw_cmd = " ".join(args.command)
    with FluxWhisperClient(ctrl) as fw:
        resp = fw.send(raw_cmd, check=False)
    _emit(resp)
    return 0 if resp.get("ok", False) else 1


def cmd_status(args: argparse.Namespace) -> int:
    dev, ctrl = resolve_device(args.port, args.serial)
    assert ctrl is not None
    with FluxWhisperClient(ctrl) as fw:
        st = fw.send("sys.status")["data"]
        out: Dict[str, Any] = {"ok": True, "control_port": ctrl, "status": st}
        if dev:
            out["device"] = dev.to_dict()
        if args.info:
            out["info"] = fw.send("sys.info")["data"]
    _emit(out)
    return 0


def cmd_attach(args: argparse.Namespace) -> int:
    _, ctrl = resolve_device(args.port, args.serial)
    assert ctrl is not None
    actions: List[Dict[str, Any]] = []
    with FluxWhisperClient(ctrl) as fw:
        if args.lease is not None:
            actions.append(fw.send(f"sys.lease sec={args.lease}"))
        st = fw.send("sys.status")["data"]
        sw = st["sw_pos"]

        if args.rail == "auto":
            if sw == "auto":
                oe_flag = "on" if args.oe else "off"
                actions.append(fw.send(f"level.auto src={args.src} oe={oe_flag}"))
            else:
                sense = fw.send("level.sense")
                actions.append(sense)
                if args.oe:
                    actions.append(fw.send("oe.set state=on"))
        elif args.rail in ("1v8", "3v3", "5v0", "off"):
            if sw == "auto":
                actions.append(fw.send(f"level.set rail={args.rail}"))
            elif sw != args.rail:
                raise RuntimeError(
                    f"Physical SW2 is set to manual '{sw}', cannot select '{args.rail}'. Move SW2 to AUTO or '{args.rail}'."
                )
            if args.oe and args.rail != "off":
                actions.append(fw.send("oe.set state=on"))
        else:
            if args.oe:
                actions.append(fw.send("oe.set state=on"))

        final_st = fw.send("sys.status")["data"]
    _emit({"ok": True, "actions": actions, "status": final_st})
    return 0


def cmd_detach(args: argparse.Namespace) -> int:
    _, ctrl = resolve_device(args.port, args.serial)
    assert ctrl is not None
    actions: List[Dict[str, Any]] = []
    with FluxWhisperClient(ctrl) as fw:
        actions.append(fw.send("oe.set state=off"))
        if args.all:
            actions.append(fw.send("wave.abort", check=False))
            actions.append(fw.send("pwr.set ch=1 state=off"))
            actions.append(fw.send("pwr.set ch=2 state=off"))
            st = fw.send("sys.status")["data"]
            if st["sw_pos"] == "auto":
                actions.append(fw.send("level.set rail=off"))
        final_st = fw.send("sys.status")["data"]
    _emit({"ok": True, "actions": actions, "status": final_st})
    return 0


def cmd_pwr(args: argparse.Namespace) -> int:
    _, ctrl = resolve_device(args.port, args.serial)
    assert ctrl is not None
    channels = ["1", "2"] if args.ch == "all" else [args.ch]
    results: List[Dict[str, Any]] = []
    with FluxWhisperClient(ctrl) as fw:
        if args.action in ("on", "off"):
            force = 1 if args.force else 0
            for ch in channels:
                cmd = f"pwr.set ch={ch} state={args.action}"
                if args.action == "on" and force:
                    cmd += " force=1"
                results.append(fw.send(cmd))
        elif args.action == "cycle":
            if args.ch == "all":
                raise RuntimeError("pwr cycle requires ch=1 or ch=2 (not all).")
            cmd = f"pwr.cycle ch={args.ch} off_ms={args.off_ms}"
            if args.wait_drop:
                cmd += " wait_drop=1"
            if args.force:
                cmd += " force=1"
            results.append(fw.send(cmd))
        elif args.action == "prot":
            for ch in channels:
                parts = [f"pwr.prot ch={ch}"]
                if args.ocp is not None:
                    parts.append(f"ocp_ma={args.ocp}")
                if args.ovp is not None:
                    parts.append(f"ovp_mv={args.ovp}")
                if args.blank_ms is not None:
                    parts.append(f"blank_ms={args.blank_ms}")
                results.append(fw.send(" ".join(parts)))
        elif args.action == "clear":
            results.append(fw.send(f"pwr.clear ch={args.ch}"))
    _emit({"ok": True, "results": results})
    return 0


def cmd_meas(args: argparse.Namespace) -> int:
    _, ctrl = resolve_device(args.port, args.serial)
    assert ctrl is not None
    with FluxWhisperClient(ctrl) as fw:
        if args.watch and args.watch > 0:
            end_t = time.monotonic() + args.watch
            t0 = time.monotonic()
            samples = []
            while time.monotonic() < end_t:
                d = fw.send(f"meas.get ch={args.ch}")["data"]
                samples.append({"t_s": round(time.monotonic() - t0, 3), **d})
                time.sleep(max(0.02, args.interval / 1000.0))
            _emit({"ok": True, "samples": samples})
            return 0

        out: Dict[str, Any] = {"ok": True, "meas": fw.send(f"meas.get ch={args.ch}")["data"]}
        if args.energy or args.reset_energy:
            rst = 1 if args.reset_energy else 0
            out["energy"] = fw.send(f"meas.energy ch={args.ch} reset={rst}")["data"]
    _emit(out)
    return 0


def _plot_wave(meta: Dict[str, Any], out_path: str) -> None:
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError as exc:
        raise RuntimeError("matplotlib is required for --plot (`pip install matplotlib`).") from exc

    t_ms = meta["t_ms"]
    series = meta["series"]
    v_cols = [c for c in meta["columns"] if c.endswith("_mv")]
    i_cols = [c for c in meta["columns"] if c.endswith("_ma")]

    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(11, 6), sharex=True)
    for c in v_cols:
        ax1.plot(t_ms, series[c], linewidth=1.1, label=c)
    ax1.axvline(0.0, color="#666666", linestyle="--", linewidth=0.9, label="trigger")
    ax1.set_ylabel("Voltage (mV)")
    ax1.set_title(
        f"FluxWhisperV2 Waveform ({meta['sample_count']} pts @ {meta['sample_rate_hz']} Hz, CRC={meta['crc16']})"
    )
    ax1.grid(True, alpha=0.35)
    ax1.legend(loc="best")

    for c in i_cols:
        ax2.plot(t_ms, series[c], linewidth=1.1, label=c)
    ax2.axvline(0.0, color="#666666", linestyle="--", linewidth=0.9)
    ax2.set_xlabel("Time relative to trigger (ms)")
    ax2.set_ylabel("Current (mA)")
    ax2.grid(True, alpha=0.35)
    ax2.legend(loc="best")

    fig.tight_layout()
    fig.savefig(out_path, dpi=150)
    plt.close(fig)


def cmd_wave(args: argparse.Namespace) -> int:
    _, ctrl = resolve_device(args.port, args.serial)
    assert ctrl is not None

    with FluxWhisperClient(ctrl) as fw:
        vin_flag = 1 if args.vin else 0
        cap = fw.send(
            f"wave.capture ch={args.ch} rate={args.rate} samples={args.samples} "
            f"pre={args.pre} trig={args.trig} vin={vin_flag}"
        )["data"]

        trig_map = {"on1": (1, "on"), "off1": (1, "off"), "on2": (2, "on"), "off2": (2, "off")}
        if args.trig in trig_map and not args.no_auto_trigger:
            ch_num, state = trig_map[args.trig]
            pre_ms = (args.samples * (args.pre / 100.0)) / max(1, args.rate) * 1000.0
            time.sleep(max(0.03, min(pre_ms / 1000.0 + 0.02, 2.0)))
            cmd = f"pwr.set ch={ch_num} state={state}"
            if state == "on" and args.force:
                cmd += " force=1"
            fw.send(cmd)

        est_s = cap.get("est_ms", 1000) / 1000.0
        deadline = time.monotonic() + max(5.0, est_s * 3.0 + 5.0)
        while True:
            st = fw.send("wave.status")["data"]
            if st["state"] == "done":
                break
            if st["state"] == "idle":
                raise RuntimeError("Waveform capture aborted unexpectedly.")
            if time.monotonic() > deadline:
                fw.send("wave.abort", check=False)
                raise TimeoutError(f"Waveform capture timed out in state '{st['state']}'")
            time.sleep(0.05)

        stats = fw.send("wave.stats")["data"]
        meta, raw_frame = fw.read_wave_binary()

    saved_files: Dict[str, str] = {}
    if args.csv:
        cols = meta["columns"]
        with open(args.csv, "w", newline="", encoding="utf-8") as f:
            writer = csv.writer(f, lineterminator="\n")
            writer.writerow(["t_ms"] + cols)
            for idx in range(meta["sample_count"]):
                writer.writerow([round(meta["t_ms"][idx], 4)] + [meta["series"][c][idx] for c in cols])
        saved_files["csv"] = os.path.abspath(args.csv)

    if args.plot:
        _plot_wave(meta, args.plot)
        saved_files["plot"] = os.path.abspath(args.plot)

    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump({"stats": stats, "meta": meta}, f, ensure_ascii=False)
        saved_files["json"] = os.path.abspath(args.json_out)

    summary = {
        "ok": True,
        "capture": cap,
        "stats": stats,
        "frame": {
            "bytes": len(raw_frame),
            "sample_rate_hz": meta["sample_rate_hz"],
            "sample_count": meta["sample_count"],
            "trigger_index": meta["trigger_index"],
            "vref_mv": meta["vref_mv"],
            "fault_during_cap": meta["fault_during_cap"],
            "crc16": meta["crc16"],
            "columns": meta["columns"],
        },
        "files": saved_files,
    }
    _emit(summary)
    return 0


def cmd_uart(args: argparse.Namespace) -> int:
    devices = discover_devices(verify=False)
    uart_dev = args.uart_port
    ctrl_dev: Optional[str] = None

    if uart_dev:
        # Guard: prevent accidentally opening Channel D (AT32F435 control) as target UART
        for d in devices:
            if _same_device_path(uart_dev, d.control_port) or _same_device_path(uart_dev, d.real_ports.get(3)):
                raise RuntimeError(
                    f"Refusing to open Channel D ('{uart_dev}', AT32F435 6 Mbps Control) as Target UART! "
                    f"Use Channel B instead: '{d.uart_port}'."
                )
        if not devices:
            ok, _ = probe_control_port(uart_dev)
            if ok:
                raise RuntimeError(
                    f"Port '{uart_dev}' responded to FluxWhisper Channel D 6 Mbps ping; it is the MCU control port, NOT Target UART!"
                )
    else:
        dev, ctrl_dev = resolve_device(None, args.serial)
        if not dev or not dev.uart_port:
            raise RuntimeError("Could not locate FluxWhisper Channel B (if01) Target UART port. Run `list` or pass --uart-port <DEV>.")
        uart_dev = dev.uart_port

    oe_state: Optional[bool] = None
    if ctrl_dev:
        try:
            with FluxWhisperClient(ctrl_dev) as fw:
                oe_state = bool(fw.send("sys.status")["data"]["oe"])
        except Exception:
            pass

    pattern = re.compile(args.until) if args.until else None
    buf = bytearray()
    matched = False

    with serial.Serial(uart_dev, args.baud, timeout=0.05) as s:
        if args.flush_before:
            s.reset_input_buffer()
        if args.send is not None:
            tx_bytes = bytes.fromhex(args.send) if args.hex else args.send.encode("utf-8").decode("unicode_escape").encode("utf-8")
            s.write(tx_bytes)
            s.flush()

        deadline = time.monotonic() + args.duration
        while time.monotonic() < deadline:
            chunk = s.read(4096)
            if chunk:
                buf.extend(chunk)
                if pattern and pattern.search(buf.decode("utf-8", errors="replace")):
                    matched = True
                    break

    text = buf.decode("utf-8", errors="replace")
    out: Dict[str, Any] = {
        "ok": True,
        "uart_port": uart_dev,
        "baud": args.baud,
        "oe": oe_state,
        "bytes_rx": len(buf),
        "matched_until": matched if pattern else None,
        "text": text,
    }
    if oe_state is False:
        out["warning"] = "FluxWhisper OE is OFF (Hi-Z); target UART TX/RX is isolated. Run `attach --oe` first."
    if args.hex:
        out["hex"] = buf.hex()
    _emit(out)
    return 0


def _query_oe_state(port: Optional[str], serial_filter: Optional[str]) -> Optional[bool]:
    try:
        _, ctrl = resolve_device(port, serial_filter)
        if ctrl:
            with FluxWhisperClient(ctrl) as fw:
                return bool(fw.send("sys.status")["data"]["oe"])
    except Exception:
        pass
    return None


def cmd_gpio(args: argparse.Namespace) -> int:
    oe_state = _query_oe_state(args.port, args.serial)
    warning = (
        "FluxWhisper OE is OFF (Hi-Z); Channel C GPIO pins are isolated from target. Run `attach --oe` first."
        if oe_state is False
        else None
    )

    with ChannelCGpio(serial_filter=args.serial) as gpio:
        if args.gpio_cmd == "read":
            raw = gpio.read_raw()
            out = {"ok": True, "backend": gpio.backend, "oe": oe_state, **gpio.decode_pins(raw)}
            if warning:
                out["warning"] = warning
            _emit(out)
            return 0

        if args.gpio_cmd == "set":
            cur_out = gpio.read_raw() & 0x0F
            new_out = cur_out
            if args.mask is not None:
                val = int(args.mask, 0)
                if not (0 <= val <= 0x0F):
                    raise ValueError(f"--mask must be 0..15 (0x0..0xF), got {args.mask}")
                new_out = val
            for assign in args.pins:
                m = re.fullmatch(r"out([0-3])=(0|1|low|high)", assign.strip().lower())
                if not m:
                    raise ValueError(f"Invalid pin assignment '{assign}'. Expected out0=1, out1=0, out2=high, etc.")
                bit = int(m.group(1))
                lvl = 1 if m.group(2) in ("1", "high") else 0
                if lvl:
                    new_out |= 1 << bit
                else:
                    new_out &= ~(1 << bit)
            if args.mask is None and not args.pins:
                raise ValueError("Specify at least one pin (e.g. out0=1) or --mask 0x05.")

            gpio.write_out_mask(new_out)
            raw = gpio.read_raw()
            out = {"ok": True, "backend": gpio.backend, "oe": oe_state, **gpio.decode_pins(raw)}
            if warning:
                out["warning"] = warning
            _emit(out)
            return 0

        if args.gpio_cmd == "pulse":
            m = re.fullmatch(r"out([0-3])", args.pin.strip().lower())
            if not m:
                raise ValueError(f"Invalid output pin '{args.pin}'. Must be out0, out1, out2, or out3.")
            bit = int(m.group(1))
            active_lvl = int(args.level)
            idle_lvl = 1 - active_lvl

            cur_out = gpio.read_raw() & 0x0F
            active_mask = (cur_out | (1 << bit)) if active_lvl else (cur_out & ~(1 << bit))
            idle_mask = (cur_out | (1 << bit)) if idle_lvl else (cur_out & ~(1 << bit))

            gpio.write_out_mask(active_mask)
            time.sleep(max(0.001, args.ms / 1000.0))
            gpio.write_out_mask(idle_mask)
            raw = gpio.read_raw()
            out = {
                "ok": True,
                "backend": gpio.backend,
                "oe": oe_state,
                "pulsed_pin": f"out{bit}",
                "pulse_level": active_lvl,
                "duration_ms": args.ms,
                **gpio.decode_pins(raw),
            }
            if warning:
                out["warning"] = warning
            _emit(out)
            return 0

        if args.gpio_cmd == "wait":
            m = re.fullmatch(r"in([0-3])", args.pin.strip().lower())
            if not m:
                raise ValueError(f"Invalid input pin '{args.pin}'. Must be in0, in1, in2, or in3.")
            bit = int(m.group(1))
            want = int(args.level)
            t0 = time.monotonic()
            deadline = t0 + args.timeout
            matched = False
            raw = gpio.read_raw()
            while True:
                raw = gpio.read_raw()
                cur = (raw >> (4 + bit)) & 1
                if cur == want:
                    matched = True
                    break
                if time.monotonic() >= deadline:
                    break
                time.sleep(max(0.002, args.poll_ms / 1000.0))
            elapsed_ms = round((time.monotonic() - t0) * 1000.0, 1)
            out = {
                "ok": matched,
                "backend": gpio.backend,
                "oe": oe_state,
                "pin": f"in{bit}",
                "expected_level": want,
                "matched": matched,
                "elapsed_ms": elapsed_ms,
                **gpio.decode_pins(raw),
            }
            if warning:
                out["warning"] = warning
            _emit(out)
            return 0 if matched else 1

    raise RuntimeError(f"Unknown gpio subcommand: {args.gpio_cmd}")


def _find_openocd(user_bin: Optional[str], target_cfg: str) -> str:
    if user_bin:
        found = shutil.which(user_bin) or (user_bin if os.path.isfile(user_bin) else None)
        if not found:
            raise RuntimeError(f"Requested OpenOCD binary not found: {user_bin}")
        return found
    candidates = ["openocd-at32", "openocd"] if "at32" in target_cfg.lower() else ["openocd", "openocd-at32"]
    for cand in candidates:
        found = shutil.which(cand)
        if found:
            return found
    raise RuntimeError("No OpenOCD binary found in PATH (tried: openocd, openocd-at32).")


def cmd_swd(args: argparse.Namespace) -> int:
    dev, ctrl = resolve_device(args.port, args.serial)
    serial_str = args.serial or (dev.serial if dev else None)

    if ctrl:
        with FluxWhisperClient(ctrl) as fw:
            st = fw.send("sys.status")["data"]
            if not st["oe"]:
                if args.ensure_oe:
                    if st["rail"] == "off" and st["sw_pos"] == "auto":
                        fw.send("level.auto src=all oe=on")
                    else:
                        fw.send("oe.set state=on")
                else:
                    raise RuntimeError(
                        "FluxWhisper OE is currently OFF (Hi-Z), so SWD/JTAG cannot communicate. "
                        "Run `attach --rail auto --oe` first or pass `--ensure-oe`."
                    )

    openocd_bin = _find_openocd(args.openocd, args.target)
    iface_cfg = Path(args.interface_cfg) if args.interface_cfg else DEFAULT_OPENOCD_IFACE_CFG
    if not iface_cfg.is_file():
        raise RuntimeError(f"OpenOCD interface config not found: {iface_cfg}")

    transport = "jtag" if args.jtag else "swd"
    cmd: List[str] = [openocd_bin]
    if serial_str and serial_str != "UNKNOWN":
        cmd += ["-c", f"set FW_SERIAL {serial_str}"]
    cmd += ["-c", f"set FW_TRANSPORT {transport}"]
    cmd += ["-c", f"set SWD_SPEED {args.speed}"]
    if args.srst:
        cmd += ["-c", "set USE_SRST 1"]
    if args.trst:
        cmd += ["-c", "set USE_TRST 1"]
    cmd += ["-f", str(iface_cfg), "-f", args.target]
    cmd += ["-c", f"adapter speed {args.speed}"]
    if not args.srst:
        # Safe for both ARM Cortex-M and non-Cortex-M (RISC-V/FPGA) JTAG targets
        cmd += ["-c", "catch { cortex_m reset_config sysresetreq }"]

    if args.cmd:
        cmd += ["-c", args.cmd]
    elif args.flash:
        fpath = os.path.abspath(args.flash)
        if not os.path.isfile(fpath):
            raise RuntimeError(f"Firmware file not found: {fpath}")
        prog_cmd = f"program {{{fpath}}} verify"
        if fpath.lower().endswith(".bin"):
            prog_cmd = f"program {{{fpath}}} {args.addr} verify"
        if args.reset:
            prog_cmd += " reset"
        prog_cmd += " exit"
        cmd += ["-c", prog_cmd]
    elif args.reset:
        cmd += ["-c", "init; reset run; shutdown"]
    elif args.halt:
        cmd += ["-c", "init; reset halt; targets; shutdown"]
    else:
        cmd += ["-c", "init; targets; shutdown"]

    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=args.timeout)
    _emit(
        {
            "ok": proc.returncode == 0,
            "transport": transport,
            "returncode": proc.returncode,
            "openocd_cmd": cmd,
            "stdout": proc.stdout,
            "stderr": proc.stderr,
        }
    )
    return proc.returncode


def cmd_cal(args: argparse.Namespace) -> int:
    _, ctrl = resolve_device(args.port, args.serial)
    assert ctrl is not None
    actions: List[Dict[str, Any]] = []
    with FluxWhisperClient(ctrl) as fw:
        if args.reset:
            actions.append(fw.send("cfg.reset"))
        if args.ina_ref1 is not None:
            save_flag = 1 if args.save else 0
            actions.append(fw.send(f"cfg.ina ref1_mv={args.ina_ref1} save={save_flag}"))
        if args.zero:
            save_flag = 1 if args.save else 0
            actions.append(fw.send(f"cfg.zero ch={args.zero} margin={args.margin} save={save_flag}"))
        if not actions and args.save:
            actions.append(fw.send("cfg.save"))
        cal_state = fw.send("cfg.cal")["data"]
        ina_state = fw.send("cfg.ina")["data"]
    _emit({"ok": True, "actions": actions, "ina": ina_state, "cal": cal_state})
    return 0


# ---------------------------------------------------------------------------
# CLI Argument Parser
# ---------------------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="fluxwhisper.py",
        description="FluxWhisperV2 Debugger, Target UART, GPIO, Power & Waveform CLI (Agent-Friendly JSON Output)",
    )
    p.add_argument("--port", help="Explicit Channel D control port (e.g. /dev/serial/by-id/...-if03-port0 or COM7)")
    p.add_argument("--serial", help="Select specific FluxWhisper board by USB serial number (e.g. FLUXBN34T9)")

    sub = p.add_subparsers(dest="subcmd", required=True)

    # list
    sp = sub.add_parser("list", help="Discover connected FluxWhisperV2 devices & verify Channel B vs Channel D ports")
    sp.add_argument("--no-verify", action="store_true", help="Skip active 6 Mbps sys.ping handshake on Channel D")
    sp.set_defaults(func=cmd_list)

    # cmd
    sp = sub.add_parser("cmd", help="Send a raw Channel D NDJSON command (e.g. sys.help, level.sense)")
    sp.add_argument("command", nargs="+", help="Raw command tokens")
    sp.set_defaults(func=cmd_raw)

    # status
    sp = sub.add_parser("status", help="Query live board status (SW2, rail, OE, VTref, CH1/CH2, faults)")
    sp.add_argument("--info", action="store_true", help="Also include sys.info (FW version, UID, SRAM, VREF, temp)")
    sp.set_defaults(func=cmd_status)

    # attach
    sp = sub.add_parser("attach", help="Detect/set logic level and optionally enable OE & safety lease")
    sp.add_argument("--rail", choices=["auto", "1v8", "3v3", "5v0", "off"], default=None, help="Target voltage rail")
    sp.add_argument("--src", choices=["all", "vtref", "swdio", "rx"], default="all", help="Auto-sense source")
    sp.add_argument("--oe", action="store_true", help="Enable level-shifter OE after rail is ready")
    sp.add_argument("--lease", type=int, default=None, help="Set Agent safety lease timeout in seconds (0..3600)")
    sp.set_defaults(func=cmd_attach)

    # detach
    sp = sub.add_parser("detach", help="Disable OE (and with --all, turn off CH1, CH2, D6, VCC_AUTO)")
    sp.add_argument("--all", action="store_true", help="Software emergency stop: shut off ALL outputs including power")
    sp.set_defaults(func=cmd_detach)

    # pwr
    sp = sub.add_parser("pwr", help="Control dual external power channels (CH1 / CH2)")
    sp.add_argument("ch", choices=["1", "2", "all"], help="Power channel")
    sp.add_argument("action", choices=["on", "off", "cycle", "prot", "clear"], help="Power operation")
    sp.add_argument("--force", action="store_true", help="Bypass VIN < 3.5V guard (dry-run only)")
    sp.add_argument("--off-ms", type=int, default=500, help="Off duration in ms for `cycle`")
    sp.add_argument("--wait-drop", action="store_true", help="Wait for VOUT < 0.5V before counting off_ms")
    sp.add_argument("--ocp", type=int, default=None, help="Over-current protection threshold (mA)")
    sp.add_argument("--ovp", type=int, default=None, help="Over-voltage protection threshold (mV)")
    sp.add_argument("--blank-ms", type=int, default=None, help="Inrush OCP blanking time (ms)")
    sp.set_defaults(func=cmd_pwr)

    # meas
    sp = sub.add_parser("meas", help="Read live voltage/current/power and accumulated energy")
    sp.add_argument("--ch", choices=["1", "2", "all"], default="all", help="Channel to read")
    sp.add_argument("--energy", action="store_true", help="Include accumulated mWh/mAh/peak stats")
    sp.add_argument("--reset-energy", action="store_true", help="Reset energy accumulators after reading")
    sp.add_argument("--watch", type=float, default=0.0, help="Continuously sample for N seconds")
    sp.add_argument("--interval", type=int, default=100, help="Watch sampling interval in ms (default 100)")
    sp.set_defaults(func=cmd_meas)

    # wave
    sp = sub.add_parser("wave", help="Capture synchronous high-speed voltage/current waveforms (CRC16 verified)")
    sp.add_argument("--ch", choices=["1", "2", "both"], required=True, help="Channel(s) to capture")
    sp.add_argument("--rate", type=int, default=10000, help="Sample rate in Hz (100..100000, default 10000)")
    sp.add_argument("--samples", type=int, default=10000, help="Sample count (up to 114688 for 1ch)")
    sp.add_argument("--pre", type=int, default=20, help="Pre-trigger percentage (0..100, default 20)")
    sp.add_argument("--trig", choices=["manual", "on1", "off1", "on2", "off2"], default="manual", help="Trigger source")
    sp.add_argument("--vin", action="store_true", help="Also capture VIN voltage")
    sp.add_argument("--force", action="store_true", help="Pass force=1 when auto-triggering on1/on2")
    sp.add_argument("--no-auto-trigger", action="store_true", help="Do not automatically send pwr.set for on/off triggers")
    sp.add_argument("--csv", help="Save decoded waveform samples to CSV file")
    sp.add_argument("--plot", help="Save voltage/current waveform plot to PNG file (requires matplotlib)")
    sp.add_argument("--json-out", help="Save full decoded waveform metadata + samples to JSON file")
    sp.set_defaults(func=cmd_wave)

    # uart
    sp = sub.add_parser("uart", help="Non-interactive target UART capture/send on Channel B (if01)")
    sp.add_argument("--uart-port", help="Explicit Channel B UART port override (guarded against Channel D)")
    sp.add_argument("--baud", type=int, default=115200, help="Target UART baud rate (default 115200)")
    sp.add_argument("--duration", type=float, default=2.0, help="Listen duration in seconds (default 2.0)")
    sp.add_argument("--send", help="Optional text (supports \\r\\n) or hex (with --hex) to send before reading")
    sp.add_argument("--hex", action="store_true", help="Treat --send as hex bytes and include hex in output")
    sp.add_argument("--until", help="Stop reading early once received text matches this regex")
    sp.add_argument("--flush-before", action="store_true", help="Flush unread UART RX buffer before listening")
    sp.set_defaults(func=cmd_uart)

    # gpio (Channel C: OUT0..3 = bits 0..3, IN0..3 = bits 4..7)
    sp = sub.add_parser("gpio", help="Read/write FT4232H Channel C 8-bit GPIO (OUT0..3=bits 0..3, IN0..3=bits 4..7)")
    gsub = sp.add_subparsers(dest="gpio_cmd", required=True)

    g_read = gsub.add_parser("read", help="Read IN0..IN3 and current OUT0..OUT3 latch")
    g_read.set_defaults(func=cmd_gpio)

    g_set = gsub.add_parser("set", help="Set OUT0..OUT3 (e.g. `gpio set out0=1 out2=0` or `--mask 0x05`)")
    g_set.add_argument("pins", nargs="*", help="Pin assignments: out0=0|1 out1=0|1 out2=0|1 out3=0|1")
    g_set.add_argument("--mask", default=None, help="Set all 4 outputs at once (0..15 / 0x0..0xF)")
    g_set.set_defaults(func=cmd_gpio)

    g_pulse = gsub.add_parser("pulse", help="Pulse an output pin (out0..out3) for N ms, then return to opposite level")
    g_pulse.add_argument("pin", help="Output pin name: out0, out1, out2, or out3")
    g_pulse.add_argument("--level", choices=["0", "1"], default="1", help="Active pulse logic level (default 1)")
    g_pulse.add_argument("--ms", type=float, default=100.0, help="Pulse duration in milliseconds (default 100)")
    g_pulse.set_defaults(func=cmd_gpio)

    g_wait = gsub.add_parser("wait", help="Wait until an input pin (in0..in3) reaches the expected logic level")
    g_wait.add_argument("pin", help="Input pin name: in0, in1, in2, or in3")
    g_wait.add_argument("--level", choices=["0", "1"], required=True, help="Expected logic level (0 or 1)")
    g_wait.add_argument("--timeout", type=float, default=5.0, help="Timeout in seconds (default 5.0)")
    g_wait.add_argument("--poll-ms", type=float, default=10.0, help="Polling interval in ms (default 10)")
    g_wait.set_defaults(func=cmd_gpio)

    # swd (SWD & JTAG via OpenOCD)
    sp = sub.add_parser("swd", help="Run OpenOCD over FluxWhisper Channel A (SWD default, --jtag for JTAG)")
    sp.add_argument("--target", default="target/stm32f4x.cfg", help="OpenOCD target config (e.g. target/at32f435xx.cfg)")
    sp.add_argument("--speed", type=int, default=4000, help="SWD/JTAG clock in kHz (default 4000, SWD verified up to 30000)")
    sp.add_argument("--srst", action="store_true", help="Enable hardware nSRST pin via Q1 (when NRST wire is connected)")
    sp.add_argument("--trst", action="store_true", help="Enable hardware nTRST pin via Q2 (JTAG mode, when nTRST is wired)")
    sp.add_argument("--jtag", action="store_true", help="Switch Channel A BL1551B mux to JTAG mode (ADBUS7=0)")
    sp.add_argument("--openocd", help="Explicit OpenOCD executable name or path")
    sp.add_argument("--interface-cfg", help="Override OpenOCD interface .cfg file path")
    sp.add_argument("--flash", help="Program and verify firmware file (.elf, .hex, or .bin)")
    sp.add_argument("--addr", default="0x08000000", help="Base flash address when flashing raw .bin")
    sp.add_argument("--reset", action="store_true", help="Reset-run target (standalone or after --flash)")
    sp.add_argument("--halt", action="store_true", help="Reset-halt target and inspect state")
    sp.add_argument("--cmd", help="Custom OpenOCD TCL command string (overrides --flash/--reset/--halt)")
    sp.add_argument("--ensure-oe", action="store_true", help="Automatically enable OE before invoking OpenOCD")
    sp.add_argument("--timeout", type=float, default=60.0, help="OpenOCD process timeout in seconds")
    sp.set_defaults(func=cmd_swd)

    # cal
    sp = sub.add_parser("cal", help="Inspect or run zero-current calibration & INA241A3 REF1 config")
    sp.add_argument("--zero", choices=["1", "2", "all"], help="Run cfg.zero with outputs OFF")
    sp.add_argument("--margin", type=int, default=2, help="Deadband margin LSB for REF1=0 mode (default 2)")
    sp.add_argument("--ina-ref1", type=int, default=None, help="Set INA241A3 REF1 voltage in mV (0 or 1800)")
    sp.add_argument("--save", action="store_true", help="Persist changes to MCU Flash")
    sp.add_argument("--reset", action="store_true", help="Reset calibration & protection config to factory defaults")
    sp.set_defaults(func=cmd_cal)

    return p


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except FluxWhisperError as exc:
        _emit(exc.resp)
        return 1
    except Exception as exc:
        _emit({"ok": False, "err": type(exc).__name__, "msg": str(exc)})
        return 1


if __name__ == "__main__":
    sys.exit(main())
