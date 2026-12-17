#include <stddef.h>
#include <stdint.h>

#include "bsp/board.h"
#include "bsp/uart.h"

/*
 * QEMU virt 机器上的 PL011 UART0
 * 输入时钟 24 MHz，按 115200 8N1 配置：
 *   BRD = 24,000,000 / (16 * 115200) = 13.0208
 *   IBRD = 13, FBRD = round(0.0208 * 64) = 1
 */
#define UART_DR         (*(volatile uint32_t *)(BOARD_UART0_BASE + 0x000))
#define UART_FR         (*(volatile uint32_t *)(BOARD_UART0_BASE + 0x018))
#define UART_IBRD       (*(volatile uint32_t *)(BOARD_UART0_BASE + 0x024))
#define UART_FBRD       (*(volatile uint32_t *)(BOARD_UART0_BASE + 0x028))
#define UART_LCR_H      (*(volatile uint32_t *)(BOARD_UART0_BASE + 0x02C))
#define UART_CR         (*(volatile uint32_t *)(BOARD_UART0_BASE + 0x030))
#define UART_IFLS       (*(volatile uint32_t *)(BOARD_UART0_BASE + 0x034))
#define UART_IMSC       (*(volatile uint32_t *)(BOARD_UART0_BASE + 0x038))
#define UART_ICR        (*(volatile uint32_t *)(BOARD_UART0_BASE + 0x044))

#define UART_FR_BUSY    (1U << 3)
#define UART_FR_RXFE    (1U << 4)
#define UART_FR_TXFF    (1U << 5)

#define UART_CR_UARTEN  (1U << 0)
#define UART_CR_TXE     (1U << 8)
#define UART_CR_RXE     (1U << 9)

#define UART_LCR_H_FEN  (1U << 4)
#define UART_LCR_H_WLEN_8 (3U << 5)

#define UART_IFLS_RX_1_8 (0U << 3)
#define UART_IMSC_RXIM   (1U << 4)
#define UART_IMSC_RTIM   (1U << 6)
#define UART_ICR_RXIC    (1U << 4)
#define UART_ICR_RTIC    (1U << 6)

static volatile uint32_t uart_irq_enabled;
static uart_rx_callback_t uart_rx_callback;

void uart_init(void)
{
    /* 先等待上一次发送完成，再关闭 UART 进行配置 */
    while (UART_FR & UART_FR_BUSY) {
    }
    UART_CR = 0;

    /* 清除所有挂起中断 */
    UART_ICR = 0x7FFU;
    UART_IMSC = 0;

    /* 波特率 115200 */
    UART_IBRD = 13;
    UART_FBRD = 1;

    /* 8N1，使能发送/接收 FIFO；RX 触发阈值设到最低 1/8 */
    UART_LCR_H = UART_LCR_H_WLEN_8 | UART_LCR_H_FEN;
    UART_IFLS = (UART_IFLS & ~(7U << 3)) | UART_IFLS_RX_1_8;

    /* 使能 UART、发送和接收 */
    UART_CR = UART_CR_UARTEN | UART_CR_TXE | UART_CR_RXE;
}

void uart_set_rx_callback(uart_rx_callback_t callback)
{
    uart_rx_callback = callback;
}

void uart_enable_rx_irq(void)
{
    UART_ICR = UART_ICR_RXIC | UART_ICR_RTIC;
    UART_IMSC |= UART_IMSC_RXIM | UART_IMSC_RTIM;
    uart_irq_enabled = 1;
}

void uart_disable_rx_irq(void)
{
    UART_IMSC &= ~(UART_IMSC_RXIM | UART_IMSC_RTIM);
    UART_ICR = UART_ICR_RXIC | UART_ICR_RTIC;
    uart_irq_enabled = 0;
}

void uart_irq_handler(void)
{
    if (!uart_irq_enabled) {
        UART_ICR = UART_ICR_RXIC | UART_ICR_RTIC;
        return;
    }

    while ((UART_FR & UART_FR_RXFE) == 0) {
        uint32_t data = UART_DR;
        if (uart_rx_callback != NULL) {
            uart_rx_callback((uint8_t)(data & 0xFFU));
        }
    }
    UART_ICR = UART_ICR_RXIC | UART_ICR_RTIC;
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
