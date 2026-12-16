#include "bsp/board.h"
#include "bsp/gic.h"
#include "bsp/timer.h"
#include "bsp/uart.h"

void board_init(void)
{
    uart_init();
    gic_init();
    timer_init();
}
