#!/usr/bin/env python3
"""
FluxWhisperV2 AT32F435 Stage-1 Hardware-in-the-Loop (HIL) Automated Test Suite.

Connects to:
  - FT4232H Channel D (UART7 @ 6,000,000 bps): command/JSON & binary wave verification
  - AT-Link Virtual COM (USART1 @ 115,200 bps): optional boot/runtime debug log capture
"""

import argparse
import glob
import json
import struct
import sys
import time
import serial


def find_port(patterns, fallback=None):
    for pat in patterns:
        matches = sorted(glob.glob(pat))
        if matches:
            return matches[0]
    return fallback


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= (b << 8)
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


class FluxWhisperClient:
    def __init__(self, port: str, baud: int = 6000000, timeout: float = 2.0):
        self.ser = serial.Serial(port, baudrate=baud, timeout=timeout)
        self.ser.reset_input_buffer()
        self.ser.reset_output_buffer()

    def close(self):
        self.ser.close()

    def cmd(self, text: str, eol: str = "\n") -> dict:
        self.ser.write((text + eol).encode("utf-8"))
        self.ser.flush()
        raw = self.ser.readline()
        if not raw:
            raise TimeoutError(f"No response for command: {text!r}")
        if not raw.endswith(b"\n"):
            raise AssertionError(f"Response did not end with LF: {raw!r}")
        line = raw.decode("utf-8")
        try:
            return json.loads(line)
        except json.JSONDecodeError as e:
            raise AssertionError(f"Invalid JSON for {text!r}: {line!r} ({e})")

    def read_exact(self, nbytes: int, timeout: float = 5.0) -> bytes:
        buf = bytearray()
        deadline = time.monotonic() + timeout
        while len(buf) < nbytes and time.monotonic() < deadline:
            chunk = self.ser.read(nbytes - len(buf))
            if chunk:
                buf.extend(chunk)
        if len(buf) != nbytes:
            raise TimeoutError(f"Binary read truncated: got {len(buf)} / {nbytes} bytes")
        return bytes(buf)

    def wave_read(self) -> tuple[dict, bytes]:
        meta = self.cmd("wave.read")
        assert meta["ok"] is True, f"wave.read failed: {meta}"
        bin_bytes = meta["data"]["bin_bytes"]
        blob = self.read_exact(bin_bytes, timeout=max(3.0, bin_bytes / 150000.0 + 2.0))
        return meta, blob


def verify_wave_blob(blob: bytes, exp_ch_mask: int, exp_samples: int, exp_pre_pct: int, bps: int):
    expected_len = 28 + exp_samples * bps + 2
    assert len(blob) == expected_len, f"Length mismatch: {len(blob)} != {expected_len}"

    hdr = struct.unpack("<HBBIIIHHII", blob[:28])
    magic, ver, ch_mask, rate_hz, sample_count, trig_idx, vref_mv, flags, v_scale, i_scale = hdr
    assert magic == 0x55AA, f"Bad magic: 0x{magic:04X}"
    assert ver == 0x01, f"Bad version: {ver}"
    assert ch_mask == exp_ch_mask, f"Bad ch_mask: {ch_mask} != {exp_ch_mask}"
    assert sample_count == exp_samples, f"Bad sample_count: {sample_count} != {exp_samples}"
    exp_trig = (exp_samples * exp_pre_pct) // 100
    assert trig_idx == exp_trig, f"Bad trigger_index: {trig_idx} != {exp_trig}"
    assert 2800 <= vref_mv <= 3600, f"Unexpected vref_mv: {vref_mv}"
    assert v_scale > 0 and i_scale > 0, f"Invalid scales: {v_scale}, {i_scale}"

    rx_crc = struct.unpack("<H", blob[-2:])[0]
    calc_crc = crc16_ccitt(blob[:-2])
    assert rx_crc == calc_crc, f"CRC16 mismatch: rx=0x{rx_crc:04X}, calc=0x{calc_crc:04X}"

    return {
        "rate_hz": rate_hz,
        "sample_count": sample_count,
        "trigger_index": trig_idx,
        "vref_mv": vref_mv,
        "flags": flags,
        "v_scale_uv_lsb": v_scale,
        "i_scale_ua_lsb": i_scale,
        "crc16": f"0x{rx_crc:04X}",
    }


def main():
    parser = argparse.ArgumentParser(description="FluxWhisperV2 Stage-1 HIL test suite")
    parser.add_argument("--port", default=None, help="FT4232H Channel D serial port (default: auto by-id if03)")
    parser.add_argument("--log-port", default=None, help="AT-Link USART1 debug log port (optional)")
    parser.add_argument("--baud", type=int, default=6000000)
    args = parser.parse_args()

    port = args.port or find_port([
        "/dev/serial/by-id/*FluxWhisper*if03*",
        "/dev/serial/by-id/*FT4232*if03*",
        "/dev/ttyUSB3",
    ])
    if not port:
        print("[FAIL] Could not locate FT4232H Channel D serial port!", file=sys.stderr)
        sys.exit(1)

    log_port = args.log_port or find_port([
        "/dev/serial/by-id/*Artery*if00*",
        "/dev/ttyACM0",
    ])
    print(f"[INFO] Control port : {port} @ {args.baud} bps")
    print(f"[INFO] Debug port   : {log_port or 'not found'}")

    fw = FluxWhisperClient(port, baud=args.baud)
    passed = 0

    def check(name, fn):
        nonlocal passed
        t0 = time.monotonic()
        detail = fn()
        dt_ms = (time.monotonic() - t0) * 1000.0
        passed += 1
        print(f"  [PASS] {name:<42} ({dt_ms:6.1f} ms) {detail or ''}")

    try:
        # Flush any startup noise with a ping
        for _ in range(3):
            try:
                r = fw.cmd("sys.ping")
                if r.get("ok"):
                    break
            except Exception:
                time.sleep(0.1)

        def t_ping_and_eol():
            r1 = fw.cmd("sys.ping", eol="\n")
            r2 = fw.cmd("SYS.PING", eol="\r\n")
            r3 = fw.cmd("  sys.ping  ", eol="\r")
            # Ensure blank lines don't produce spurious output
            fw.ser.write(b"\r\n\n\r")
            r4 = fw.cmd("sys.ping", eol="\n")
            for r in (r1, r2, r3, r4):
                assert r["ok"] and r["data"]["pong"] is True
            return f"uptime={r4['data']['uptime_ms']} ms (LF/CRLF/CR OK)"

        check("1. sys.ping + cross-platform EOL", t_ping_and_eol)

        def t_info_sram():
            r = fw.cmd("sys.info")
            assert r["ok"] is True
            d = r["data"]
            assert d["sram_kb"] == 512, f"Expected 512 KB SRAM, got {d['sram_kb']}"
            assert d["wave_max_samples"] == 114688
            assert 2900 <= d["vref_mv"] <= 3550, f"vref_mv={d['vref_mv']}"
            assert -10.0 <= d["mcu_temp_c"] <= 95.0, f"mcu_temp_c={d['mcu_temp_c']}"
            return f"v{d['fw_ver']} SRAM={d['sram_kb']}KB VREF={d['vref_mv']}mV T={d['mcu_temp_c']}C UID={d['uid'][:8]}.."

        check("2. sys.info (512KB SRAM + VREF + Temp)", t_info_sram)

        def t_help():
            r_all = fw.cmd("sys.help")
            assert r_all["ok"] and len(r_all["data"]["commands"]) >= 20
            r_pwr = fw.cmd("sys.help domain=pwr")
            assert r_pwr["ok"] and len(r_pwr["data"]["commands"]) == 4
            r_bad = fw.cmd("sys.help domain=nope")
            assert r_bad["ok"] is False and r_bad["err"] == "INVALID_DOMAIN" and "hint" in r_bad
            return f"total_cmds={len(r_all['data']['commands'])}"

        check("3. sys.help self-discovery & error hint", t_help)

        def t_status_and_safe_boot():
            r = fw.cmd("sys.status")
            assert r["ok"] is True
            d = r["data"]
            assert d["oe"] is False, f"Expected OE=false on boot, got {d['oe']}"
            assert d["ch1"]["state"] == "off" and d["ch2"]["state"] == "off"
            assert d["d6"] is False
            return f"sw={d['sw_pos']} rail={d['rail']} vport={d['vport_mv']}mV vtref={d['vtref_mv']}mV oe={d['oe']}"

        check("4. sys.status (OE safe OFF, SW2, Vport)", t_status_and_safe_boot)

        def t_level_and_oe():
            rs = fw.cmd("level.sense")
            assert rs["ok"] is True
            rg = fw.cmd("level.guard vtref=on")
            assert rg["ok"] and rg["data"]["vtref_guard"] is True

            st = fw.cmd("sys.status")["data"]
            sw = st["sw_pos"]
            if sw == "auto":
                # Test Break-Before-Make switching across 1v8 -> 3v3 -> 5v0 -> off
                for rail, lo, hi in [("1v8", 1530, 2070), ("3v3", 2805, 3795), ("5v0", 4250, 5750)]:
                    rl = fw.cmd(f"level.set rail={rail}")
                    assert rl["ok"], f"level.set {rail} failed: {rl}"
                    assert lo <= rl["data"]["vport_mv"] <= hi, f"vport={rl['data']['vport_mv']}"
                    assert rl["data"]["oe"] is False
                roe_on = fw.cmd("oe.set state=on")
                assert roe_on["ok"] and roe_on["data"]["oe"] is True
                roe_off = fw.cmd("oe.set state=off")
                assert roe_off["ok"] and roe_off["data"]["oe"] is False
                fw.cmd("level.set rail=off")
                return "AUTO BBM 1v8/3v3/5v0 + OE toggle OK"
            else:
                # Manual position: level.set must reject with SW_NOT_AUTO
                rl = fw.cmd("level.set rail=3v3")
                assert rl["ok"] is False and rl["err"] == "SW_NOT_AUTO"
                roe_on = fw.cmd("oe.set state=on")
                assert roe_on["ok"] and roe_on["data"]["oe"] is True
                roe_off = fw.cmd("oe.set state=off")
                assert roe_off["ok"] and roe_off["data"]["oe"] is False
                return f"MANUAL ({sw}) SW_NOT_AUTO + OE toggle OK (vport={roe_on['data']['vport_mv']}mV)"

        check("5. Level sense/switch & OE interlock", t_level_and_oe)

        def t_pwr_and_d6():
            # Note: CH2 may currently have external power attached; verify VIN_TOO_LOW on unpowered channel if any
            m_all = fw.cmd("meas.get ch=all")["data"]
            unpowered_ch = 1 if m_all["ch1"]["vin_mv"] < 3500 else (2 if m_all["ch2"]["vin_mv"] < 3500 else None)
            if unpowered_ch is not None:
                r_blk = fw.cmd(f"pwr.set state=on ch={unpowered_ch}")  # also tests order-independent params!
                assert r_blk["ok"] is False and r_blk["err"] == "VIN_TOO_LOW", f"Unexpected: {r_blk}"

            # With force=1: CH2 turns ON and D6 MUST turn ON
            r_on = fw.cmd("pwr.set force=1 state=on ch=2")
            assert r_on["ok"] and r_on["data"]["state"] == "on" and r_on["data"]["d6"] is True

            time.sleep(0.05)
            rm = fw.cmd("meas.get ch=all")
            assert rm["ok"] and rm["data"]["ch2"]["state"] == "on"

            re = fw.cmd("meas.energy ch=2 reset=1")
            assert re["ok"] and re["data"]["elapsed_ms"] >= 30

            # Turn CH2 OFF and verify D6 turns OFF
            r_off = fw.cmd("pwr.set ch=2 state=off")
            assert r_off["ok"] and r_off["data"]["state"] == "off" and r_off["data"]["d6"] is False

            # Test CH1 force on/off & power cycle
            assert fw.cmd("pwr.set ch=1 state=on force=1")["ok"]
            assert fw.cmd("pwr.set ch=1 state=off")["ok"]
            assert fw.cmd("pwr.cycle ch=2 off_ms=80 force=1")["ok"]
            time.sleep(0.15)
            st_after = fw.cmd("sys.status")["data"]
            assert st_after["ch2"]["state"] == "on" and st_after["d6"] is True
            assert fw.cmd("pwr.set ch=2 state=off")["ok"]

            # Test protection config
            rp = fw.cmd("pwr.prot ch=1 ocp_ma=8000 ovp_mv=48000 blank_ms=10")
            assert rp["ok"] and rp["data"]["ocp_ma"] == 8000
            fw.cmd("pwr.prot ch=1 ocp_ma=10000 ovp_mv=55000 blank_ms=5")
            return "VIN_TOO_LOW guard, force=1 CH1/CH2, D6 sync, cycle, energy OK"

        check("6. Power control, D6 sync & energy", t_pwr_and_d6)

        def t_wave_small():
            rc = fw.cmd("wave.capture samples=10000 rate=20000 ch=1 pre=20 trig=manual")
            assert rc["ok"], f"capture failed: {rc}"
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline:
                ws = fw.cmd("wave.status")
                if ws["data"]["state"] == "done":
                    break
                time.sleep(0.05)
            assert ws["data"]["state"] == "done", f"Capture did not finish: {ws}"
            st = fw.cmd("wave.stats")
            assert st["ok"] and "vout_avg_mv" in st["data"]
            _, blob = fw.wave_read()
            info = verify_wave_blob(blob, exp_ch_mask=0x01, exp_samples=10000, exp_pre_pct=20, bps=4)
            return f"10k@20kSPS {len(blob)}B CRC={info['crc16']}"

        check("7. Wave capture 1ch (10k @ 20kSPS + CRC16)", t_wave_small)

        def t_wave_dual_and_vin():
            # Dual channel without VIN (8 B/sample)
            rc = fw.cmd("wave.capture ch=both rate=20000 samples=10000 pre=25 trig=manual")
            assert rc["ok"]
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline:
                ws = fw.cmd("wave.status")
                if ws["data"]["state"] == "done":
                    break
                time.sleep(0.05)
            assert ws["data"]["state"] == "done"
            _, blob = fw.wave_read()
            info1 = verify_wave_blob(blob, exp_ch_mask=0x03, exp_samples=10000, exp_pre_pct=25, bps=8)

            # Single channel WITH VIN (6 B/sample packed)
            rc2 = fw.cmd("wave.capture ch=2 vin=1 rate=10000 samples=4000 pre=10 trig=manual")
            assert rc2["ok"]
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline:
                ws2 = fw.cmd("wave.status")
                if ws2["data"]["state"] == "done":
                    break
                time.sleep(0.05)
            assert ws2["data"]["state"] == "done"
            _, blob2 = fw.wave_read()
            info2 = verify_wave_blob(blob2, exp_ch_mask=0x06, exp_samples=4000, exp_pre_pct=10, bps=6)
            return f"both:{len(blob)}B({info1['crc16']}) ch2+vin:{len(blob2)}B({info2['crc16']})"

        check("8. Wave capture dual-ch & VIN packed", t_wave_dual_and_vin)

        def t_wave_full_448kb():
            # Full 448 KB upper SRAM capture (114,688 samples @ 100 kSPS) with trig=on2
            rc = fw.cmd("wave.capture ch=1 rate=100000 samples=114688 pre=20 trig=on2")
            assert rc["ok"], f"Full 448KB capture failed: {rc}"
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline:
                ws = fw.cmd("wave.status")
                if ws["data"]["state"] == "done":
                    break
                time.sleep(0.05)
            assert ws["data"]["state"] == "done", f"448KB capture stuck: {ws}"

            # trig=on2 should have turned ON CH2 & D6!
            s_chk = fw.cmd("sys.status")["data"]
            assert s_chk["ch2"]["state"] == "on" and s_chk["d6"] is True, f"trig=on2 did not enable CH2/D6: {s_chk}"

            t_tx = time.monotonic()
            _, blob = fw.wave_read()
            tx_s = time.monotonic() - t_tx
            info = verify_wave_blob(blob, exp_ch_mask=0x01, exp_samples=114688, exp_pre_pct=20, bps=4)
            kbps = (len(blob) / 1024.0) / tx_s
            fw.cmd("pwr.set ch=2 state=off")
            return f"448KB({len(blob)}B) @ {kbps:.1f} KB/s CRC={info['crc16']} trig=on2 OK"

        check("9. Wave 448KB full SRAM @ 100kSPS + 6Mbps", t_wave_full_448kb)

        def t_lease_watchdog():
            assert fw.cmd("pwr.set ch=2 state=on force=1")["ok"]
            rl = fw.cmd("sys.lease sec=2")
            assert rl["ok"] and rl["data"]["lease_sec"] == 2
            time.sleep(2.4)
            st = fw.cmd("sys.status")["data"]
            assert st["ch2"]["state"] == "off" and st["d6"] is False, f"Lease did not shut off CH2: {st}"
            assert st["oe"] is False
            assert "lease_expired" in st["faults"], f"Expected lease_expired fault: {st['faults']}"
            fw.cmd("sys.lease sec=0")
            fw.cmd("pwr.clear ch=all")
            return "2s lease auto-shutoff CH2/D6/OE OK"

        check("10. Agent lease safety watchdog", t_lease_watchdog)

        def t_flash_cfg():
            r0 = fw.cmd("cfg.cal ch=vout1 offset=3 gain=1.005")
            assert r0["ok"] and r0["data"]["offset"] == 3
            rs = fw.cmd("cfg.save")
            assert rs["ok"] and rs["data"]["saved"] is True
            rr = fw.cmd("cfg.reset")
            assert rr["ok"] and rr["data"]["reset"] is True
            rc = fw.cmd("cfg.cal")
            assert rc["ok"] and rc["data"]["vout1"]["offset"] == 0
            return f"Flash save/reset at {rs['data']['addr']} OK"

        check("11. Flash config save & reset", t_flash_cfg)

        print(f"\n[SUCCESS] All {passed}/{passed} Stage-1 HIL tests passed!")

    finally:
        # Leave board in safe state
        try:
            fw.cmd("sys.lease sec=0")
            fw.cmd("oe.set state=off")
            fw.cmd("pwr.set ch=1 state=off")
            fw.cmd("pwr.set ch=2 state=off")
        except Exception:
            pass
        fw.close()


if __name__ == "__main__":
    main()
