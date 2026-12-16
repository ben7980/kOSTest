# mini-os (AArch64)

一个面向 ARM AArch64 的极简裸机操作系统工程。当前已完成第 0~7 阶段：搭建交叉编译工具链与最小工程骨架，将内核编译为可引导 ELF 镜像，在 QEMU `virt` 机器上启动，初始化 PL011 UART 并通过简易 `kprintf` 输出内核日志；配置 AArch64 异常向量表、GICv2 与 ARM Generic Timer，支持定时器中断与每秒 tick 计数；结合链接脚本内核边界实现基于位图的 4KiB 物理页分配器；定义线程控制块与独立内核栈，通过汇编级上下文切换实现内核线程，并由定时器中断驱动抢占式轮转调度；支持 GDB 远程调试与单步执行。第 6 阶段完成工程分层：`arch/aarch64`、`bsp/qemu_virt`、`kernel` 三层隔离，并通过 CMake 的 `-DARCH` / `-DBOARD` 选择目标架构与板级支持包。第 7 阶段完成任务状态机与阻塞延时：TCB 增加 `THREAD_BLOCKED`、`wake_tick` 和延时链表，`os_delay()/os_sleep()` 将当前线程挂起，tick 到期后重新放入 READY 并立即参与调度。

## 1. 目标平台与约定

| 项目 | 说明 |
| --- | --- |
| 架构 | ARM AArch64 (`aarch64`) |
| 语言 | C + 少量 GNU 汇编 |
| 宿主机 | Ubuntu 22.04 x86_64（已在真实环境验证） |
| 交叉编译器 | `aarch64-linux-gnu-gcc` 11.4.0 |
| 模拟器 | `qemu-system-aarch64` 6.2.0（`-machine virt,gic-version=2 -cpu cortex-a72`） |
| 构建系统 | CMake 3.22.1 + Ninja 1.10.1 |
| 调试器 | `gdb-multiarch` 12.1 |
| 内核加载地址 | `0x40000000`（QEMU `virt` 内存起始地址） |
| 物理内存 | `0x40000000 - 0x48000000`（128 MiB，顶部 1 MiB 预留） |
| 页大小 | 4 KiB，位图（bitmap）物理页分配器 |
| 串口 | PL011 UART0，物理地址 `0x09000000` |
| 中断控制器 | GICv2：GICD `0x08000000`，GICC `0x08010000` |
| 定时器 | ARM Generic Timer 物理定时器（CNTP），PPI 中断号 30，100Hz |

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
├── CMakeLists.txt                  # ARCH/BOARD 选择、构建、运行、调试目标
├── cmake/aarch64-toolchain.cmake   # AArch64 交叉编译工具链配置
├── arch/aarch64/
│   ├── arch.cmake                  # 架构源文件、头文件、编译选项、QEMU/GDB 程序
│   ├── boot.S                      # 启动汇编：屏蔽异常、设置 SP_EL1、清零 bss、跳转 kmain
│   ├── vectors.S                   # 2KiB 对齐异常向量表、现场保存/恢复、IRQ 入口
│   ├── context.S                   # 汇编级上下文切换：保存/恢复 x19~x30 与 SP
│   ├── trap.c                      # VBAR_EL1 初始化、ESR/FAR 读取
│   └── include/arch/
│       ├── barrier.h               # DSB/ISB 内存屏障封装
│       ├── cpu.h                   # WFI 等 CPU 操作封装
│       ├── irq.h                   # 开关中断与 DAIF 保存/恢复封装
│       ├── context.h               # context_switch/thread_trampoline 声明
│       └── trap.h                  # struct trap_frame 与异常寄存器接口
├── bsp/qemu_virt/
│   ├── board.cmake                 # 板级源文件、链接脚本、QEMU machine/cpu/memory
│   ├── board.c                     # 板级初始化：UART -> GIC -> Timer
│   ├── uart.c                      # PL011 UART 初始化（115200 8N1）与轮询发送
│   ├── gic.c                       # GICv2 初始化、使能/应答/EOI
│   ├── timer.c                     # ARM Generic Timer（CNTP）100Hz 周期中断
│   ├── linker.ld                   # QEMU virt 链接脚本（加载地址、段布局、64KiB 栈）
│   └── include/bsp/
│       ├── board.h                 # RAM/UART/GIC 基址与 board_init()
│       ├── uart.h                  # UART 接口声明
│       ├── gic.h                   # GIC 接口声明
│       └── timer.h                 # 定时器接口声明
├── kernel/
│   ├── kernel.cmake                # 内核源文件与头文件目录
│   ├── kernel.c                    # kmain、页分配自检、A 阻塞延时/B 运行演示
│   ├── kprintf.c                   # kprintf / ksnprintf
│   ├── pmm.c                       # 位图物理页分配器：alloc_page/free_page
│   ├── thread.c                    # TCB、状态机、延时链表、创建/调度/tick/退出
│   ├── trap.c                      # 统一 IRQ 分发、异常诊断与停机
│   └── include/kernel/
│       ├── kprintf.h               # 日志接口声明
│       ├── pmm.h                   # 物理页分配器接口
│       ├── thread.h                # 线程/调度器接口、os_delay/os_sleep
│       └── trap.h                  # 通用 trap 接口
└── scripts/
    ├── debug.sh                    # 自动启动 QEMU(-s -S) 并调用 GDB
    └── debug.gdb                   # GDB 初始化脚本：连接 :1234 并在 kmain 下断点
```

### 3.1 分层约定

- `arch/<arch>/`：只放与 CPU 架构相关的内容，包括启动汇编、异常向量、上下文切换、中断开关和内存屏障封装。
- `bsp/<board>/`：只放与具体板卡相关的内容，包括链接脚本、UART/GIC/定时器初始化、外设基址和 QEMU 启动参数。
- `kernel/`：放与架构/板卡无关的内核机制，包括主入口、调度器、线程、物理内存分配、日志与通用异常策略。
- CMake 根据 `ARCH` 加载 `arch/${ARCH}/arch.cmake` 和 `cmake/${ARCH}-toolchain.cmake`，根据 `BOARD` 加载 `bsp/${BOARD}/board.cmake`。

## 4. 编译方法

在工程根目录执行：

```bash
# 1) 配置（默认 ARCH=aarch64, BOARD=qemu_virt）
cmake -B build -G Ninja -DARCH=aarch64 -DBOARD=qemu_virt

# 2) 编译
cmake --build build
```

> `CMakeLists.txt` 会根据 `ARCH` 自动加载 `arch/${ARCH}/arch.cmake` 与 `cmake/${ARCH}-toolchain.cmake`。
> 根据 `BOARD` 自动加载 `bsp/${BOARD}/board.cmake`，并从中取得链接脚本和 QEMU 参数。
> 两个变量都有默认值，只写 `cmake -B build -G Ninja` 也会选择 `aarch64/qemu_virt`。

### 编译产物

| 文件 | 说明 |
| --- | --- |
| `build/kernel.elf` | ELF64 AArch64 可执行镜像，含调试符号，可直接被 QEMU `-kernel` 加载 |
| `build/kernel.bin` | 由 `objcopy -O binary` 生成的原始二进制镜像 |
| `build/kernel.map` | 链接映射文件，可用于检查符号地址与段布局 |
| `build/compile_commands.json` | 编译数据库，可供 clangd / IDE 使用 |

### 主要编译/链接选项

- C 编译：`-ffreestanding -fno-builtin -fno-stack-protector -fno-pie -mgeneral-regs-only -march=armv8-a -Wall -Wextra -Werror -O2 -g`
- 链接：`-nostdlib -nostartfiles -no-pie -Wl,-T,bsp/qemu_virt/linker.ld -Wl,--build-id=none -Wl,--gc-sections`
- 裸机环境不启用 FP/SIMD 寄存器保存（`-mgeneral-regs-only`），中断入口保持最简。

### 清理后重新编译

```bash
rm -rf build
cmake -B build -G Ninja -DARCH=aarch64 -DBOARD=qemu_virt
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
    -machine virt,gic-version=2 \
    -cpu cortex-a72 \
    -m 128M \
    -nographic \
    -kernel build/kernel.elf
```

### 预期输出

```
[mini-os] Hello OS!
[mini-os] Stage 3: memory layout and bitmap page allocator.
[pmm] RAM: 0x40000000 - 0x48000000 (128 MiB)
[pmm] kernel image: 0x40000000 - 0x400249b0
[pmm] page size: 4096 bytes, usable pages: 32512, free pages: 32475
[pmm] free pages before alloc: 32475
[pmm] alloc[0] = 0x40025000
[pmm] alloc[1] = 0x40026000
[pmm] alloc[2] = 0x40027000
[pmm] alloc[3] = 0x40028000
[pmm] wrote and verified 4 pages x 4096 bytes
[pmm] freed all pages, free pages restored: 32475
[pmm] realloc[0] = 0x40025000
[pmm] realloc[1] = 0x40026000
[pmm] realloc[2] = 0x40027000
[pmm] realloc[3] = 0x40028000
[pmm] allocator self-test PASSED
[mini-os] Stage 2: exception vectors + GICv2 + generic timer (100 Hz).
[mini-os] Stage 4: kernel threads with independent stacks.
[mini-os] Stage 5: preemptive round-robin scheduler (25-tick timeslice).
[mini-os] Stage 7: blocking delay with READY/RUNNING/BLOCKED states.
[thread] A: stack 0x400048c0 - 0x400088c0, initial sp=0x40008860
[thread] B: stack 0x40008900 - 0x4000c900, initial sp=0x4000c8a0
[thread] scheduler ready: A id=1, B id=2, preemptive round-robin (25 ticks)
[thread] starting preemptive threads (Ctrl-A X to quit)
[delay] A requesting 100-tick sleep
[delay] A woke at tick=100 (start=0, elapsed=100)
[delay] A requesting 100-tick sleep
[thread] B running (work=114485908, tick=100)
[delay] A woke at tick=200 (start=100, elapsed=100)
[delay] A requesting 100-tick sleep
[thread] B running (work=228699279, tick=200)
[delay] A woke at tick=300 (start=200, elapsed=100)
[delay] A requesting 100-tick sleep
[thread] B running (work=342886960, tick=300)
...
```

定时器每 10ms 触发一次 IRQ，中断处理中重新装载定时器并累加 tick。第 5 阶段起，定时器 IRQ 在完成 EOI 后调用 `thread_tick()`：每 25 个 tick（250ms）将当前 RUNNING 线程置为 READY，并切换到下一个 READY 线程。第 7 阶段 A 线程改为阻塞延时演示：A 在 tick=0 调用 `os_delay(100)` 后进入 BLOCKED 并让出 CPU，B 持续运行并打印；tick=100 时 `thread_tick()` 唤醒 A，A 记录 `elapsed=100`，随后再次睡眠。`work` 的绝对值取决于宿主机速度，每次运行会不同。

### 5.1 kprintf 格式支持

`kprintf()` 输出到 PL011 UART（`\n` 自动转为 `\r\n`）；`ksnprintf()` 格式化到内存缓冲区。

- 格式符：`%c`、`%s`、`%d`、`%i`、`%u`、`%x`、`%X`、`%p`、`%%`
- 长度修饰：`l`、`ll`、`z`
- 标志：`-`（左对齐）、`0`（零填充）
- 宽度：十进制数字，例如 `%08x`、`%-8s`、`%5d`
- 暂不支持：精度、浮点数、`+`/空格标志

### 5.2 异常向量与定时器中断

- 启动汇编将 `PSTATE.SPSel` 置 1（EL1h），使用 `SP_EL1`，对应向量表 `Current EL with SPx` 槽位。
- `arch/aarch64/vectors.S` 中的 `vector_table` 按 2KiB 对齐，16 个槽位（每项 0x80 字节）；EL1h 的 IRQ 槽位跳转到 `irq_entry`，其余槽位进入 `unexpected_entry` 并打印 ESR/ELR/FAR 等诊断信息后停机。
- `irq_entry` 保存 x0~x30、ELR_EL1、SPSR_EL1 到栈上的 `struct trap_frame`，调用 C 层统一分发函数 `irq_dispatch()`，返回后恢复现场并执行 `eret`。
- GICv2 使能 PPI 30（非安全物理定时器），`gic_ack()` 读取 `GICC_IAR`，处理完成后写 `GICC_EOIR`。定时器中断在 EOI 之后才调用调度器，避免把仍处于 active 状态的中断带到另一个线程。
- 定时器通过 `CNTFRQ_EL0` 获取频率，按 `TIMER_HZ=100` 计算重装值写入 `CNTP_TVAL_EL0`，并置 `CNTP_CTL_EL0.ENABLE=1`；每次中断重装 `CNTP_TVAL_EL0`。

### 5.3 物理内存布局与页分配器

- RAM 范围固定为 `0x40000000 - 0x48000000`（QEMU `-m 128M`），页大小 4 KiB。
- 内核镜像使用链接脚本导出的 `__kernel_start` / `__kernel_end` 标记；`__kernel_end` 包含 `.bss`、64 KiB 启动栈、线程栈和位图。
- 顶部 1 MiB 预留（`BOARD_RAM_RESERVED_TOP`），避免分配器覆盖 QEMU 固件/设备树区域。
- 内核镜像与低地址区域在位图中标记为已占用；从 `__kernel_end` 向上按页对齐后开始分配。
- 位图使用 512 个 `uint64_t`（4 KiB）表示 32768 个物理页，位于内核 `.bss`，本身不会被分配出去。
- `alloc_page()` 按搜索提示扫描空闲位，返回 4 KiB 对齐的物理地址；无可用页时返回 `NULL`。
- `free_page()` 校验地址范围、页对齐、内核保留区与重复释放，非法地址会被忽略。
- 初始化后自检：连续申请 4 页、检查对齐/不与内核或其他页重叠、整页写入并校验、释放后计数恢复、重新申请并再次释放。

### 5.4 内核线程与上下文切换

- `struct thread` 是线程控制块（TCB），包含保存的栈指针、16 KiB 独立内核栈、名称、入口、线程 ID、状态、`wake_tick` 和延时链表指针；最多支持 `MAX_THREADS=4` 个线程。
- `thread_create()` 在 TCB 栈顶构造初始上下文：`x19` 存放线程入口地址，`x30` 存放 `thread_trampoline`，其余被调用者保存寄存器清零，`sp` 指向上下文帧底部。
- `context_switch(old_sp, new_sp)` 在 `arch/aarch64/context.S` 中实现：将 x19~x28、x29(fp)、x30(lr) 压入当前栈，把当前 SP 写入 `*old_sp`，切换到 `new_sp`，恢复寄存器后 `ret` 返回。
- 新线程第一次被调度时从 `thread_trampoline` 开始，通过 `blr x19` 进入线程入口；进入入口前执行 `msr daifclr, #2`，确保线程首次从 IRQ 上下文启动时也会开启 IRQ、可被后续定时器抢占；若入口返回则调用 `thread_exit()`。
- `thread_yield()` 保留为协作式让出接口：将当前线程置为 READY，选择下一个 READY 线程并切换；没有其他可运行线程时继续运行当前线程。
- `os_delay(ticks)` 将当前 RUNNING 线程置为 BLOCKED，记录绝对唤醒节拍 `wake_tick = now + ticks`，插入按 `wake_tick` 升序的延时链表，然后切换到下一个 READY 线程；`os_sleep()` 是它的别名。
- 线程入口运行在各自的栈上，定时器 IRQ 会使用当前线程的栈保存中断现场；A 通过 `os_delay()` 阻塞，B 持续忙循环并定期打印，以验证阻塞唤醒与抢占。
- 线程打印时短暂执行 `arch_irq_disable()`/`arch_irq_enable()`，防止定时器在 `kprintf()` 输出中途切换线程导致行内容交错。
- `thread_exit()` 将 TCB 标记为空闲，并切换到下一个可运行线程；若线程仍挂在延时链表上会先移除；若没有线程则进入 `wfi` 停机。

### 5.5 抢占式轮转调度

- `kernel/include/kernel/thread.h` 中 `THREAD_TIMESLICE_TICKS=25`，对应 100Hz 定时器下的 250ms 时间片。
- 定时器 IRQ 路径：`irq_entry` 保存现场 → `irq_dispatch()` → `timer_irq_handler()` 累加 tick → `gic_eoi()` → `thread_tick()`。
- `thread_tick()` 每个 tick 先检查延时链表，唤醒所有 `wake_tick <= now` 的线程；只要本轮有线程到期，就立即触发切换。
- 没有到期线程时，`thread_tick()` 每 25 个 tick 做一次 RR：将当前 RUNNING 线程改为 READY，按 TCB 顺序选择下一个 READY 线程，更新 `current`/`current_index`，然后调用 `context_switch()`。
- 抢占发生在 IRQ 上下文中：被切出线程的栈上保留着 `irq_dispatch()` → `thread_tick()` → `context_switch()` 的调用链；恢复后继续返回 `irq_dispatch()`，最终恢复 trap frame 并 `eret` 回到被中断的线程代码。
- 新线程首次被调度时可能在 IRQ 屏蔽状态下开始执行，因此 `thread_trampoline` 显式清 `PSTATE.I`，避免新线程永久关中断而无法被再次抢占。
- 定时器中断先 EOI 再切换，防止旧中断的 active 状态跨线程保留；每个线程使用独立栈，中断现场和调度调用链互不覆盖。

### 5.6 任务状态机与阻塞延时

状态转换：

- `READY -> RUNNING`：调度器选中该线程。
- `RUNNING -> READY`：时间片到期或被 `thread_yield()` 让出 CPU。
- `RUNNING -> BLOCKED`：当前线程调用 `os_delay(ticks)`。
- `BLOCKED -> READY`：`thread_tick()` 发现 `wake_tick <= timer_get_ticks()`。
- `RUNNING -> UNUSED`：线程入口返回或显式退出。

实现要点：

- `wake_tick` 使用绝对 tick 值，延时链表按 `wake_tick` 升序插入；最大 4 个 TCB 时插入/扫描开销都很小。
- `os_delay()` 使用 `arch_irq_save()` 保存并关闭 IRQ，保证“状态改为 BLOCKED、插入链表、选择下一个线程、切换上下文”这一组操作不会被 tick 中断打断。
- 线程被唤醒并重新调度后，`os_delay()` 通过 `arch_irq_restore()` 恢复进入延时前的 DAIF 状态。
- `thread_tick()` 在每个 tick 都检查到期项；到期线程不必等到 25-tick 时间片边界即可被调度，满足 100 tick 延时后立即恢复。
- 当前实现要求调用 `os_delay()` 时存在另一个 READY 线程；若没有可切换线程，函数会直接返回，避免单线程环境下无上下文可切换而死锁。

验收观察：

- A 在 tick=0 进入 BLOCKED，B 在 tick=100、200、300、400 持续打印。
- A 分别在 tick=100、200、300、400 被唤醒，日志中的 `elapsed=100` 表示请求的 100 个 tick 已到点。
- GDB 在 `wake_expired(now=100)` 处可观察 A 的状态为 `THREAD_BLOCKED=3`、`wake_tick=100`，随后 A 变为 READY 并被调度。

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
    -machine virt,gic-version=2 \
    -cpu cortex-a72 \
    -m 128M \
    -nographic \
    -kernel build/kernel.elf \
    -s -S
```

终端 2（启动 GDB）：

```bash
gdb-multiarch build/kernel.elf \
    -ex "set architecture aarch64" \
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
break irq_dispatch          # 在中断分发入口下断点（配合定时器中断）
break timer_irq_handler     # 在定时器中断处理函数下断点
break context_switch        # 在上下文切换函数下断点
break thread_tick           # 在定时器抢占/唤醒调度点下断点
break os_delay              # 在阻塞延时入口下断点
break wake_expired          # 在到期唤醒检查处下断点
break thread_yield          # 在协作式让出点下断点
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
- **修改链接脚本后未重新链接**：`kernel.elf` 已将 `bsp/qemu_virt/linker.ld` 声明为 `LINK_DEPENDS`，`cmake --build build` 会自动触发重新链接。
- **QEMU 窗口无输出**：确认使用 `-nographic`（或 `-serial stdio`）并加载的是 ELF 镜像 `build/kernel.elf`。
- **没有打印线程输出**：确认 `thread_create()` 返回非负值、`thread_start()` 被调用，且定时器 IRQ 正常（调度依赖 tick）。
- **只有一个线程持续运行、不切换**：确认 `THREAD_TIMESLICE_TICKS` 能被定时器 tick 整除、`irq_dispatch()` 在 EOI 后调用了 `thread_tick()`，并检查 `thread_trampoline` 是否执行了 `msr daifclr, #2`。
- **A 调用 `os_delay()` 后不恢复**：确认 `thread_tick()` 每个 tick 都调用了 `wake_expired()`，且 `wake_tick` 使用的是绝对 tick；同时检查定时器 tick 是否持续递增。
- **A 的 `elapsed` 比请求值大**：延时从 `os_delay()` 内部读取的当前 tick 开始计算；若日志在调用前打印时间戳，打印本身可能跨越一个 tick。当前演示在 `os_delay()` 前立即读取 `start`，正常情况下应看到精确的 100。
- **线程输出行互相穿插**：检查线程打印是否用 `arch_irq_disable()`/`arch_irq_enable()` 包裹；否则定时器可能在 `kprintf()` 中途抢占并切到另一个打印线程。
- **上下文切换后崩溃或卡死**：检查线程栈是否 16 字节对齐、初始上下文的 x19/x30 是否指向入口与 trampoline、`context_switch` 保存/恢复顺序是否与初始帧布局一致。
- **出现 `UNEXPECTED EXCEPTION`**：日志会打印 vector 编号、`ESR_EL1`、`ELR_EL1`、`FAR_EL1`、`SPSR_EL1` 以及 x0~x3，可结合 `aarch64-linux-gnu-objdump -d build/kernel.elf` 定位 faulting 指令。
- **`alloc_page()` 返回 `NULL`**：说明可用页已耗尽；检查 `pmm_free_pages()` 输出以及是否存在未释放的页。
- **修改了 QEMU 内存大小**：`bsp/qemu_virt/include/bsp/board.h` 中的 `BOARD_RAM_SIZE` 必须与 `bsp/qemu_virt/board.cmake` 的 `BOARD_QEMU_MEMORY` / QEMU `-m` 参数一致（当前固定 128 MiB），否则位图覆盖范围与实际 RAM 不符。
