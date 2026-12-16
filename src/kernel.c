#include <stdint.h>
#include "kprintf.h"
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

    kprintf("\n");
    kprintf("[mini-os] Hello OS!\n");
    kprintf("[mini-os] Stage 1: PL011 UART initialized, kprintf ready.\n");
    kprintf("[mini-os] kprintf test: dec=%d neg=%d u=%u hex=%x HEX=%X ptr=%p char=%c str=%s pct=%%\n",
            12345, -12345, 4294967295u, 0xdeadbeefu, 0xCAFEBABEu,
            (void *)0x40000000UL, 'K', "ok");
    kprintf("[mini-os] width test: [%08x] [%-8s] [%5d] [%-5d] [%08llu]\n",
            0xabcu, "hi", 42, 42, 0x123456789abcdef0ULL);
    kprintf("[mini-os] Kernel halted; attach GDB or press Ctrl-A X to quit.\n");

    halt_forever();
}
