#!/usr/bin/env bash
# 启动 QEMU（-s -S）并用 GDB 连接，断点停在 kmain
set -euo pipefail

KERNEL=${1:?usage: debug.sh <kernel.elf> <qemu> <gdb> <machine> <cpu> <memory> <smp> <arch>}
QEMU=${2:?missing QEMU executable}
GDB=${3:?missing GDB executable}
QEMU_MACHINE=${4:?missing QEMU machine}
QEMU_CPU=${5:?missing QEMU CPU}
QEMU_MEMORY=${6:?missing QEMU memory size}
QEMU_SMP=${7:?missing QEMU SMP CPU count}
GDB_ARCH=${8:?missing GDB architecture}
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

"${QEMU}" -machine "${QEMU_MACHINE}" -cpu "${QEMU_CPU}" -m "${QEMU_MEMORY}" \
    -smp "${QEMU_SMP}" \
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

"${GDB}" -q "${KERNEL}" \
    -ex "set architecture ${GDB_ARCH}" \
    -x "${SRC_DIR}/scripts/debug.gdb"
