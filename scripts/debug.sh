#!/usr/bin/env bash
# 启动 QEMU（-s -S）并用 gdb-multiarch 连接，断点停在 kmain
set -euo pipefail

KERNEL=${1:?usage: debug.sh <kernel.elf> [qemu] [gdb]}
QEMU=${2:-qemu-system-aarch64}
GDB=${3:-gdb-multiarch}
SRC_DIR=$(cd "$(dirname "$0")/.." && pwd)
SERIAL_LOG="$(dirname "$KERNEL")/serial.log"

QEMU_PID=""
cleanup() {
    if [[ -n "${QEMU_PID}" ]] && kill -0 "${QEMU_PID}" 2>/dev/null; then
        kill "${QEMU_PID}" 2>/dev/null || true
        wait "${QEMU_PID}" 2>/dev/null || true
    fi
}
trap cleanup EXIT

"${QEMU}" -machine virt,gic-version=2 -cpu cortex-a72 -m 128M \
    -kernel "${KERNEL}" \
    -display none -monitor none \
    -serial file:"${SERIAL_LOG}" \
    -s -S &
QEMU_PID=$!

# 等待 QEMU gdbstub 监听 1234 端口
for _ in $(seq 1 50); do
    if (exec 3<>/dev/tcp/127.0.0.1/1234) 2>/dev/null; then
        exec 3>&- 3<&-
        break
    fi
    sleep 0.1
done

"${GDB}" -q "${KERNEL}" -x "${SRC_DIR}/scripts/debug.gdb"
