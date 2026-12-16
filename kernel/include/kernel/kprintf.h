#ifndef MINI_OS_KERNEL_KPRINTF_H
#define MINI_OS_KERNEL_KPRINTF_H

#include <stddef.h>

/* 内核日志输出到 BSP 控制台；\n 自动转换为 \r\n */
void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* 格式化到内存缓冲区，返回值同 vsnprintf：不含结尾 '\0' 的目标长度 */
int ksnprintf(char *buf, size_t size, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#endif
