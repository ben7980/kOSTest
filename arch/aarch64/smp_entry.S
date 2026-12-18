#include "arch/secondary_defs.h"

    .section .bss.secondary_stacks, "aw", %nobits
    .balign 16
    .global secondary_stacks
    .type secondary_stacks, %object
secondary_stacks:
    .space SECONDARY_STACK_SIZE * ARCH_MAX_CPUS
    .size secondary_stacks, . - secondary_stacks

    .section .text.smp_entry, "ax"
    .global secondary_entry
    .type secondary_entry, %function
secondary_entry:
    /* 屏蔽异常，切到 SP_EL1 并使用按 context_id 选择的独立启动栈。 */
    msr daifset, #0xf
    msr spsel, #1
    ldr x1, =secondary_stacks
    lsl x2, x0, #SECONDARY_STACK_SHIFT
    add x1, x1, x2
    mov x2, #SECONDARY_STACK_SIZE
    add x1, x1, x2
    mov sp, x1
    bl smp_secondary_main

1:
    wfi
    b 1b
    .size secondary_entry, . - secondary_entry
