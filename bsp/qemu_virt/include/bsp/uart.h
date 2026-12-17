#ifndef MINI_OS_BSP_UART_H
#define MINI_OS_BSP_UART_H

#include <stdint.h>

#define IRQ_UART0 33U

typedef void (*uart_rx_callback_t)(uint8_t byte);

void uart_init(void);
void uart_putc(char c);
void uart_puts(const char *s);
/* Register drain callback and unmask RX/timeout interrupts. / 注册排空回调并使能接收/超时中断。 */
void uart_set_rx_callback(uart_rx_callback_t callback);
void uart_enable_rx_irq(void);
void uart_disable_rx_irq(void);
/* Drain RX FIFO and clear UART interrupt flags. / 排空接收 FIFO 并清除 UART 中断标志。 */
void uart_irq_handler(void);

#endif
