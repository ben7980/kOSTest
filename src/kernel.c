#include <stdint.h>
#include "uart.h"

static void halt_forever(void)
{
    for (;;) {
        __asm__ volatile("wfi");
    }
}

void kmain(void)
{
    uart_init();
    uart_puts("\n");
    uart_puts("[mini-os] Hello from AArch64!\n");
    uart_puts("[mini-os] Stage 0 boot OK (QEMU virt / PL011 UART).\n");
    uart_puts("[mini-os] Kernel halted; attach GDB or press Ctrl-A X to quit.\n");
    halt_forever();
}
