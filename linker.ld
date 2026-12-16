/* QEMU virt 机器的物理内存从 0x40000000 开始 */
ENTRY(_start)

SECTIONS
{
    . = 0x40000000;
    __kernel_start = .;

    /* 启动代码必须位于镜像最前面，向量表按 2KiB 对齐 */
    .text : {
        KEEP(*(.text.boot))
        . = ALIGN(0x800);
        KEEP(*(.text.vectors))
        *(.text .text.*)
    }

    .rodata : ALIGN(16) {
        *(.rodata .rodata.*)
    }

    .data : ALIGN(16) {
        *(.data .data.*)
    }

    .bss (NOLOAD) : ALIGN(16) {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
        __bss_end = .;

        /* 64 KiB 内核栈 */
        . = . + 0x10000;
        . = ALIGN(16);
        __stack_top = .;
    }

    __kernel_end = .;

    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}
