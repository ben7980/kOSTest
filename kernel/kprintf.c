#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/spinlock.h"
#include "bsp/uart.h"
#include "kernel/kprintf.h"

/*
 * 极简 kprintf/ksnprintf 实现。
 *
 * 支持：
 *   %c %s %d %i %u %x %X %p %%
 *   长度修饰：l / ll / z
 *   标志：'-'（左对齐）、'0'（零填充）
 *   宽度：十进制数字（不支持精度/浮点）
 */

typedef void (*emit_fn)(void *ctx, char c);

static struct spinlock console_lock = SPINLOCK_INITIALIZER;

typedef struct {
    emit_fn emit;
    void *ctx;
    int count;
} out_t;

static void out_char(out_t *out, char c)
{
    out->emit(out->ctx, c);
    out->count++;
}

static void out_str_n(out_t *out, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        out_char(out, s[i]);
    }
}

static void out_pad(out_t *out, char pad, int n)
{
    for (int i = 0; i < n; i++) {
        out_char(out, pad);
    }
}

static size_t str_len(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

/* 将无符号数按 base（10/16）转为字符，返回长度，不写结尾 NUL */
static int format_uint(char *dst, unsigned long long v, unsigned int base, int upper)
{
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char rev[24];
    int n = 0;

    do {
        rev[n++] = digits[v % base];
        v /= base;
    } while (v != 0);

    for (int i = 0; i < n; i++) {
        dst[i] = rev[n - 1 - i];
    }
    return n;
}

static void format_number(out_t *out, unsigned long long value, int negative,
                          unsigned int base, int upper, int is_ptr,
                          int zero, int left, int width)
{
    char digits[24];
    char prefix[2];
    int prefix_len = 0;
    int digit_len = format_uint(digits, value, base, upper);
    int total_len;
    int pad;

    if (negative) {
        prefix[prefix_len++] = '-';
    } else if (is_ptr) {
        prefix[prefix_len++] = '0';
        prefix[prefix_len++] = 'x';
    }

    total_len = prefix_len + digit_len;
    pad = width > total_len ? width - total_len : 0;

    if (left) {
        out_str_n(out, prefix, (size_t)prefix_len);
        out_str_n(out, digits, (size_t)digit_len);
        out_pad(out, ' ', pad);
    } else if (zero) {
        out_str_n(out, prefix, (size_t)prefix_len);
        out_pad(out, '0', pad);
        out_str_n(out, digits, (size_t)digit_len);
    } else {
        out_pad(out, ' ', pad);
        out_str_n(out, prefix, (size_t)prefix_len);
        out_str_n(out, digits, (size_t)digit_len);
    }
}

static int kvformat(emit_fn emit, void *ctx, const char *fmt, va_list ap)
{
    out_t out = { emit, ctx, 0 };
    const char *p = fmt;

    while (*p != '\0') {
        if (*p != '%') {
            out_char(&out, *p++);
            continue;
        }

        p++; /* 跳过 '%' */

        if (*p == '%') {
            out_char(&out, '%');
            p++;
            continue;
        }

        int left = 0;
        int zero = 0;
        for (;;) {
            if (*p == '-') {
                left = 1;
                p++;
            } else if (*p == '0') {
                zero = 1;
                p++;
            } else {
                break;
            }
        }
        if (left) {
            zero = 0; /* 左对齐时忽略零填充 */
        }

        int width = 0;
        while (*p >= '0' && *p <= '9') {
            width = width * 10 + (*p - '0');
            p++;
        }

        /* 0=int, 1=long, 2=long long, 3=size_t */
        int length = 0;
        if (*p == 'l') {
            p++;
            if (*p == 'l') {
                length = 2;
                p++;
            } else {
                length = 1;
            }
        } else if (*p == 'z') {
            length = 3;
            p++;
        }

        char spec = *p;
        if (spec == '\0') {
            break; /* 格式串以不完整的 '%' 结尾 */
        }
        p++;

        switch (spec) {
        case 'c': {
            char c = (char)va_arg(ap, int);
            int pad = width > 1 ? width - 1 : 0;
            if (!left) {
                out_pad(&out, ' ', pad);
            }
            out_char(&out, c);
            if (left) {
                out_pad(&out, ' ', pad);
            }
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (s == NULL) {
                s = "(null)";
            }
            size_t len = str_len(s);
            int pad = width > (int)len ? width - (int)len : 0;
            if (!left) {
                out_pad(&out, ' ', pad);
            }
            out_str_n(&out, s, len);
            if (left) {
                out_pad(&out, ' ', pad);
            }
            break;
        }
        case 'd':
        case 'i': {
            long long sv;
            if (length == 0) {
                sv = va_arg(ap, int);
            } else if (length == 1) {
                sv = va_arg(ap, long);
            } else if (length == 2) {
                sv = va_arg(ap, long long);
            } else {
                sv = (long long)va_arg(ap, size_t);
            }
            int negative = sv < 0;
            unsigned long long mag = negative
                ? 0ULL - (unsigned long long)sv
                : (unsigned long long)sv;
            format_number(&out, mag, negative, 10, 0, 0, zero, left, width);
            break;
        }
        case 'u':
        case 'x':
        case 'X': {
            unsigned long long uv;
            if (length == 0) {
                uv = va_arg(ap, unsigned int);
            } else if (length == 1) {
                uv = va_arg(ap, unsigned long);
            } else if (length == 2) {
                uv = va_arg(ap, unsigned long long);
            } else {
                uv = va_arg(ap, size_t);
            }
            unsigned int base = (spec == 'u') ? 10U : 16U;
            int upper = (spec == 'X');
            format_number(&out, uv, 0, base, upper, 0, zero, left, width);
            break;
        }
        case 'p': {
            uintptr_t ptr = (uintptr_t)va_arg(ap, void *);
            format_number(&out, (unsigned long long)ptr, 0, 16, 0, 1,
                          zero, left, width);
            break;
        }
        default:
            /* 未知格式符：原样输出 '%' 和该字符 */
            out_char(&out, '%');
            out_char(&out, spec);
            break;
        }
    }

    return out.count;
}

static void uart_emit(void *ctx, char c)
{
    (void)ctx;
    if (c == '\n') {
        uart_putc('\r');
    }
    uart_putc(c);
}

typedef struct {
    char *buf;
    size_t size;
    size_t len;
} buf_writer_t;

static void buf_emit(void *ctx, char c)
{
    buf_writer_t *w = (buf_writer_t *)ctx;
    if (w->size > 0 && w->len + 1 < w->size) {
        w->buf[w->len] = c;
    }
    w->len++;
}

void kprintf(const char *fmt, ...)
{
    va_list ap;
    irq_state_t state = spin_lock_irqsave(&console_lock);
    va_start(ap, fmt);
    (void)kvformat(uart_emit, NULL, fmt, ap);
    va_end(ap);
    spin_unlock_irqrestore(&console_lock, state);
}

int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    buf_writer_t w = { buf, size, 0 };
    va_list ap;
    va_start(ap, fmt);
    int n = kvformat(buf_emit, &w, fmt, ap);
    va_end(ap);

    if (size > 0) {
        size_t term = w.len < size ? w.len : size - 1;
        buf[term] = '\0';
    }
    return n;
}
