    .section .text.context, "ax"

/*
 * void context_switch(uint64_t **old_sp, uint64_t *new_sp)
 *   x0 = 保存当前 SP 的地址
 *   x1 = 下一个线程的 SP
 *
 * 只保存 AArch64 调用约定中的被调用者保存寄存器：
 *   x19-x28, x29(fp), x30(lr)
 *
 * 性能：12 个通用寄存器 + SP，96 B 栈帧；不触碰 FP/SIMD；核心路径约 18 条
 * 指令（6 组 stp、6 组 ldp、SP 保存/切换/恢复与 ret）。
 */
    .global context_switch
    .type context_switch, %function
context_switch:
    sub sp, sp, #96
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]

    mov x2, sp
    str x2, [x0]
    mov sp, x1

    ldp x19, x20, [sp, #0]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    add sp, sp, #96
    ret
    .size context_switch, . - context_switch

/*
 * 新线程第一次被调度时从这里开始：
 *   x19 = 线程入口地址，x30 = thread_trampoline
 * 返回地址由恢复的 x30 决定，栈指针已指向线程栈顶。
 * 新线程可能是在定时器 IRQ 屏蔽状态下首次被调度的，因此先清 PSTATE.I，
 * 否则线程会永久关中断、无法再被后续 tick 抢占。
 */
    .global thread_trampoline
    .type thread_trampoline, %function
thread_trampoline:
    msr daifclr, #2
    blr x19
    b thread_exit
    .size thread_trampoline, . - thread_trampoline
