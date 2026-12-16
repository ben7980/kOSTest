# mini-os (AArch64)

一个面向 ARM AArch64 的极简裸机操作系统工程。当前已完成第 0~1 阶段：搭建交叉编译工具链与最小工程骨架，将内核编译为可引导 ELF 镜像，在 QEMU `virt` 机器上启动，初始化 PL011 UART 并通过简易 `kprintf` 输出内核日志，支持 GDB 远程调试与单步执行。

## 1. 目标平台与约定

| 项目 | 说明 |
| --- | --- |
| 架构 | ARM AArch64 (`aarch64`) |
| 语言 | C + 少量 GNU 汇编 |
| 宿主机 | Ubuntu 22.04 x86_64（已在真实环境验证） |
| 交叉编译器 | `aarch64-linux-gnu-gcc` 11.4.0 |
| 模拟器 | `qemu-system-aarch64` 6.2.0（`-machine virt -cpu cortex-a72`） |
| 构建系统 | CMake 3.22.1 + Ninja 1.10.1 |
| 调试器 | `gdb-multiarch` 12.1 |
| 内核加载地址 | `0x40000000`（QEMU `virt` 内存起始地址） |
| 串口 | PL011 UART0，物理地址 `0x09000000` |

## 2. 编译环境搭建

在 Ubuntu 22.04 上执行：

```bash
sudo apt-get update
sudo apt-get install -y \
    gcc-aarch64-linux-gnu \
    binutils-aarch64-linux-gnu \
    qemu-system-arm \
    gdb-multiarch \
    cmake \
    ninja-build
```

说明：

- `gcc-aarch64-linux-gnu`：AArch64 交叉编译器；`binutils-aarch64-linux-gnu` 提供 `aarch64-linux-gnu-objcopy`、`readelf`、`objdump`、`size` 等工具。
- `qemu-system-arm`：提供 `qemu-system-aarch64` 可执行文件。
- `gdb-multiarch`：系统自带的 `gdb` 通常只支持 x86_64，无法调试 AArch64 目标，必须使用 `gdb-multiarch`。
- 本工程使用 `-nostdlib -ffreestanding` 裸机编译，不依赖目标平台 libc。

### 验证工具链

```bash
aarch64-linux-gnu-gcc --version
aarch64-linux-gnu-objcopy --version
qemu-system-aarch64 --version
gdb-multiarch --version
cmake --version
ninja --version
```

所有命令均应正常输出版本信息。

## 3. 工程结构

```
.
├── CMakeLists.txt                  # 构建、运行、调试目标定义
├── cmake/aarch64-toolchain.cmake   # CMake 交叉编译工具链配置
├── linker.ld                       # 链接脚本（加载地址、段布局、64KiB 栈）
├── src/
│   ├── boot.S                      # 启动汇编：屏蔽异常、设置栈、清零 bss、跳转 kmain
│   ├── kernel.c                    # 内核入口 kmain，打印 Hello OS! 与自检信息后进入 wfi 停机循环
│   ├── kprintf.c                   # 简易 kprintf / ksnprintf 格式化实现
│   ├── kprintf.h                   # kprintf 接口声明
│   ├── uart.c                      # PL011 UART 初始化（115200 8N1）与轮询发送实现
│   └── uart.h                      # UART 接口声明
└── scripts/
    ├── debug.sh                    # 自动启动 QEMU(-s -S) 并调用 gdb-multiarch
    └── debug.gdb                   # GDB 初始化脚本：连接 :1234 并在 kmain 下断点
```

## 4. 编译方法

在工程根目录执行：

```bash
# 1) 配置（生成 Ninja 构建文件）
cmake -B build -G Ninja

# 2) 编译
cmake --build build
```

> `CMakeLists.txt` 会自动加载 `cmake/aarch64-toolchain.cmake`，无需手动指定工具链。
> 如需显式指定，也可使用：
> `cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-toolchain.cmake`

### 编译产物

| 文件 | 说明 |
| --- | --- |
| `build/kernel.elf` | ELF64 AArch64 可执行镜像，含调试符号，可直接被 QEMU `-kernel` 加载 |
| `build/kernel.bin` | 由 `objcopy -O binary` 生成的原始二进制镜像 |
| `build/kernel.map` | 链接映射文件，可用于检查符号地址与段布局 |
| `build/compile_commands.json` | 编译数据库，可供 clangd / IDE 使用 |

### 主要编译/链接选项

- C 编译：`-ffreestanding -fno-builtin -fno-stack-protector -fno-pie -mgeneral-regs-only -march=armv8-a -Wall -Wextra -Werror -O2 -g`
- 链接：`-nostdlib -nostartfiles -no-pie -Wl,-T,linker.ld -Wl,--build-id=none -Wl,--gc-sections`
- 裸机环境不启用 FP/SIMD 寄存器保存（`-mgeneral-regs-only`），中断入口保持最简。

### 清理后重新编译

```bash
rm -rf build
cmake -B build -G Ninja
cmake --build build
```

## 5. 在 QEMU 中运行

### 方式一：使用 CMake 目标

```bash
cmake --build build --target run
```

串口输出到当前终端，按 `Ctrl-A` 然后按 `X` 退出 QEMU。

### 方式二：手动执行 QEMU

```bash
qemu-system-aarch64 \
    -machine virt \
    -cpu cortex-a72 \
    -m 128M \
    -nographic \
    -kernel build/kernel.elf
```

### 预期输出

```
[mini-os] Hello OS!
[mini-os] Stage 1: PL011 UART initialized, kprintf ready.
[mini-os] kprintf test: dec=12345 neg=-12345 u=4294967295 hex=deadbeef HEX=CAFEBABE ptr=0x40000000 char=K str=ok pct=%
[mini-os] width test: [00000abc] [hi      ] [   42] [42   ] [1311768467463790320]
[mini-os] Kernel halted; attach GDB or press Ctrl-A X to quit.
```

输出后内核在 `wfi` 循环中停机。

## 5.1 kprintf 格式支持

`kprintf()` 输出到 PL011 UART（`\n` 自动转为 `\r\n`）；`ksnprintf()` 格式化到内存缓冲区。

- 格式符：`%c`、`%s`、`%d`、`%i`、`%u`、`%x`、`%X`、`%p`、`%%`
- 长度修饰：`l`、`ll`、`z`
- 标志：`-`（左对齐）、`0`（零填充）
- 宽度：十进制数字，例如 `%08x`、`%-8s`、`%5d`
- 暂不支持：精度、浮点数、`+`/空格标志

## 6. GDB 调试

### 方式一：使用 CMake 一键调试

```bash
cmake --build build --target debug
```

该目标会：

1. 后台启动 QEMU，附加 `-s -S`（监听 `localhost:1234` 并停在复位入口）；
2. 运行 `gdb-multiarch`，自动连接目标，在 `kmain` 设置断点并继续执行；
3. 命中断点后进入交互式 GDB；退出 GDB 时自动结束 QEMU。

### 方式二：分终端手动调试

终端 1（启动 QEMU 并等待 GDB 连接）：

```bash
qemu-system-aarch64 \
    -machine virt \
    -cpu cortex-a72 \
    -m 128M \
    -nographic \
    -kernel build/kernel.elf \
    -s -S
```

终端 2（启动 GDB）：

```bash
gdb-multiarch build/kernel.elf \
    -ex "target remote :1234" \
    -ex "break kmain" \
    -ex "continue"
```

常用 GDB 命令：

```
info registers pc sp cpsr   # 查看关键寄存器
x/8i $pc                    # 反汇编当前指令附近
stepi                       # 单步执行一条指令
break kmain                 # 在 kmain 下断点
continue                    # 继续运行
layout src                  # 进入 TUI 源码视图（可选）
detach                      # 脱离目标，内核继续运行
quit                        # 退出 GDB
```

### 方式三：仅启动 QEMU 等待 GDB

```bash
cmake --build build --target qemu-gdb
```

QEMU 会停在复位入口等待 `gdb-multiarch` 连接 `localhost:1234`。

调试时串口输出同时记录在 `build/serial.log`（`debug` 目标）。

## 7. 常见问题

- **`gdb` 报错 `Undefined item: "aarch64"`**：使用的是 x86_64 专用 `gdb`，请改用 `gdb-multiarch`。
- **`gdb-multiarch: command not found`**：执行 `sudo apt-get install -y gdb-multiarch`。
- **`ninja: command not found`**：执行 `sudo apt-get install -y ninja-build`，或改用 `cmake -B build`（Makefile 生成器）。
- **GDB 连接 `:1234` 失败**：确认 QEMU 启动参数包含 `-s -S`，且端口 1234 未被其他 QEMU 实例占用。
- **修改链接脚本后未重新链接**：`kernel.elf` 已将 `linker.ld` 声明为 `LINK_DEPENDS`，`cmake --build build` 会自动触发重新链接。
- **QEMU 窗口无输出**：确认使用 `-nographic`（或 `-serial stdio`）并加载的是 ELF 镜像 `build/kernel.elf`。
