#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJ_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${PROJ_DIR}/build"
ELF_FILE="${BUILD_DIR}/FluxWhisperV2.elf"
PROBE_VID_PID="${ATLINK_PROBE:-2e3c:f000}"
CHIP="${AT32_CHIP:-AT32F435CDT7}"

export PATH="$HOME/.local/bin:$HOME/.cargo/bin:$PATH"

echo "[1/2] Building FluxWhisperV2..."
if [ ! -f "${BUILD_DIR}/build.ninja" ] && [ ! -f "${BUILD_DIR}/Makefile" ]; then
    if command -v ninja >/dev/null 2>&1; then
        cmake -G Ninja -S "${PROJ_DIR}" -B "${BUILD_DIR}"
    else
        cmake -S "${PROJ_DIR}" -B "${BUILD_DIR}"
    fi
fi
cmake --build "${BUILD_DIR}"

echo "[2/2] Flashing ${ELF_FILE} via AT-Link (${PROBE_VID_PID}, chip=${CHIP})..."
if command -v probe-rs >/dev/null 2>&1; then
    probe-rs download --probe "${PROBE_VID_PID}" --chip "${CHIP}" --verify "${ELF_FILE}"
    probe-rs reset --probe "${PROBE_VID_PID}" --chip "${CHIP}"
    echo "[OK] Flashed and reset via probe-rs."
elif command -v openocd-at32 >/dev/null 2>&1; then
    openocd-at32 -f "${SCRIPT_DIR}/openocd_atlink.cfg" \
        -c "program ${ELF_FILE} verify reset exit"
    echo "[OK] Flashed and reset via openocd-at32."
else
    echo "[ERR] Neither probe-rs nor openocd-at32 found in PATH." >&2
    exit 1
fi
