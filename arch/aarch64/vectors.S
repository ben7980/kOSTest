    .section .text.vectors, "ax"
    .balign 0x800
    .global vector_table
    .type vector_table, %function

/*
 * AArch64 异常向量表，共 16 项，每项 0x80 字节：
 *   0x000 Current EL with SP0    Sync / IRQ / FIQ / SError
 *   0x200 Current EL with SPx    Sync / IRQ / FIQ / SError
 *   0x400 Lower EL AArch64       Sync / IRQ / FIQ / SError
 *   0x600 Lower EL AArch32       Sync / IRQ / FIQ / SError
 */
.macro vector_entry id
    .balign 0x80
.if (\id == 5)
    b irq_entry
.else
    mov x2, #\id
    b unexpected_entry
.endif
.endm

vector_table:
    vector_entry 0
    vector_entry 1
    vector_entry 2
    vector_entry 3

    vector_entry 4
    vector_entry 5
    vector_entry 6
    vector_entry 7

    vector_entry 8
    vector_entry 9
    vector_entry 10
    vector_entry 11

    vector_entry 12
    vector_entry 13
    vector_entry 14
    vector_entry 15
    .size vector_table, . - vector_table

.macro save_context
    sub sp, sp, #272
    stp x0, x1, [sp, #0]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp x8, x9, [sp, #64]
    stp x10, x11, [sp, #80]
    stp x12, x13, [sp, #96]
    stp x14, x15, [sp, #112]
    stp x16, x17, [sp, #128]
    stp x18, x19, [sp, #144]
    stp x20, x21, [sp, #160]
    stp x22, x23, [sp, #176]
    stp x24, x25, [sp, #192]
    stp x26, x27, [sp, #208]
    stp x28, x29, [sp, #224]
    str x30, [sp, #240]
    mrs x0, elr_el1
    mrs x1, spsr_el1
    stp x0, x1, [sp, #248]
.endm

.macro restore_context
    ldp x0, x1, [sp, #248]
    msr elr_el1, x0
    msr spsr_el1, x1
    ldp x0, x1, [sp, #0]
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp x8, x9, [sp, #64]
    ldp x10, x11, [sp, #80]
    ldp x12, x13, [sp, #96]
    ldp x14, x15, [sp, #112]
    ldp x16, x17, [sp, #128]
    ldp x18, x19, [sp, #144]
    ldp x20, x21, [sp, #160]
    ldp x22, x23, [sp, #176]
    ldp x24, x25, [sp, #192]
    ldp x26, x27, [sp, #208]
    ldp x28, x29, [sp, #224]
    ldr x30, [sp, #240]
    add sp, sp, #272
    eret
.endm

irq_entry:
    save_context
    mov x0, sp
    bl irq_dispatch
    restore_context

unexpected_entry:
    save_context
    mov x0, sp
    mov x1, x2
    bl exception_dispatch
    b .
