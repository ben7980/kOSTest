    .section .text.boot, "ax"
    .global _start
    .type _start, %function

_start:
    /* 屏蔽所有异常（DAIF: Debug, SError, IRQ, FIQ） */
    msr daifset, #0xf

    /* 使用 SP_EL1（EL1h），与向量表 Current EL with SPx 槽位对应 */
    msr spsel, #1
    ldr x0, =__stack_top
    mov sp, x0

    /* 清零 .bss */
    ldr x0, =__bss_start
    ldr x1, =__bss_end
1:
    cmp x0, x1
    b.hs 2f
    str xzr, [x0], #8
    b 1b
2:
    /* 跳转到 C 内核入口 */
    bl kmain

    /* kmain 正常不应返回；若返回则停在这里 */
3:
    wfi
    b 3b
    .size _start, . - _start
