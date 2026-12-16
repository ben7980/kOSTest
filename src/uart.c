#include <stdint.h>
#include "uart.h"

/* QEMU virt 机器上的 PL011 UART0 */
#define UART0_BASE    0x09000000UL
#define UART_DR       (*(volatile uint32_t *)(UART0_BASE + 0x00))
#define UART_FR       (*(volatile uint32_t *)(UART0_BASE + 0x18))
#define UART_FR_TXFF  (1U << 5)

void uart_init(void)
{
    /* QEMU virt 的 PL011 上电即可使用，无需额外配置 */
}

void uart_putc(char c)
{
    while (UART_FR & UART_FR_TXFF) {
    }
    UART_DR = (uint32_t)(unsigned char)c;
}

void uart_puts(const char *s)
{
    while (*s != '\0') {
        if (*s == '\n') {
            uart_putc('\r');
        }
        uart_putc(*s);
        s++;
    }
}
