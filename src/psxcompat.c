/* psxcompat.c - C library pieces the PsyQ runtime lacks */
#include "psxcompat.h"

static int fmt_number(char *out, int size, unsigned long value, int negative, int base, int upper,
                      int width, int zero, int left)
{
    char tmp[16];
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0, len, pad, i, pos = 0;

    do {
        tmp[n++] = digits[value % base];
        value /= base;
    } while (value && n < 15);
    len = n + (negative ? 1 : 0);
    pad = width > len ? width - len : 0;
    if (!left && !zero) {
        for (i = 0; i < pad && pos < size; i++) {
            out[pos++] = ' ';
        }
    }
    if (negative && pos < size) {
        out[pos++] = '-';
    }
    if (!left && zero) {
        for (i = 0; i < pad && pos < size; i++) {
            out[pos++] = '0';
        }
    }
    while (n && pos < size) {
        out[pos++] = tmp[--n];
    }
    if (left) {
        for (i = 0; i < pad && pos < size; i++) {
            out[pos++] = ' ';
        }
    }
    return pos;
}

static int psx_vsnprintf(char *buf, int size, const char *fmt, va_list ap)
{
    int pos = 0;
    char c;

    if (size <= 0) {
        return 0;
    }
    size--;
    while ((c = *fmt++) != 0 && pos < size) {
        int width = 0, zero = 0, left = 0, prec = -1;
        if (c != '%') {
            buf[pos++] = c;
            continue;
        }
        c = *fmt++;
        while (c == '-' || c == '0') {
            if (c == '-') {
                left = 1;
            } else {
                zero = 1;
            }
            c = *fmt++;
        }
        while (c >= '0' && c <= '9') {
            width = width * 10 + (c - '0');
            c = *fmt++;
        }
        if (c == '.') {
            prec = 0;
            c = *fmt++;
            while (c >= '0' && c <= '9') {
                prec = prec * 10 + (c - '0');
                c = *fmt++;
            }
        }
        while (c == 'l' || c == 'h') {
            c = *fmt++;
        }
        if (prec >= 0 && (c == 'd' || c == 'i' || c == 'u' || c == 'x' || c == 'X') && prec > width) {
            width = prec;
            zero = 1;
        }
        switch (c) {
        case 'd':
        case 'i': {
            long v = va_arg(ap, long);
            pos += fmt_number(buf + pos, size - pos, v < 0 ? -v : v, v < 0, 10, 0, width, zero, left);
            break;
        }
        case 'u':
            pos += fmt_number(buf + pos, size - pos, va_arg(ap, unsigned long), 0, 10, 0, width, zero, left);
            break;
        case 'x':
        case 'X':
        case 'p':
            pos += fmt_number(buf + pos, size - pos, va_arg(ap, unsigned long), 0, 16, c == 'X', width, zero, left);
            break;
        case 'c':
            buf[pos++] = (char)va_arg(ap, int);
            break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            int len = 0, i;
            if (!s) {
                s = "(null)";
            }
            while (s[len] && (prec < 0 || len < prec)) {
                len++;
            }
            if (!left) {
                for (i = len; i < width && pos < size; i++) {
                    buf[pos++] = ' ';
                }
            }
            for (i = 0; i < len && pos < size; i++) {
                buf[pos++] = s[i];
            }
            if (left) {
                for (i = len; i < width && pos < size; i++) {
                    buf[pos++] = ' ';
                }
            }
            break;
        }
        case '%':
            buf[pos++] = '%';
            break;
        case 0:
            fmt--;
            break;
        default:
            buf[pos++] = '%';
            if (pos < size) {
                buf[pos++] = c;
            }
            break;
        }
    }
    buf[pos] = 0;
    return pos;
}

int vsprintf(char *buf, const char *fmt, va_list ap)
{
    return psx_vsnprintf(buf, 1024, fmt, ap);
}

int psx_snprintf(char *buf, int size, const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = psx_vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

int fprintf(FILE *f, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int n;
    (void)f;
    va_start(ap, fmt);
    n = psx_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    printf("%s", buf);
    return n;
}

int strcasecmp(const char *a, const char *b)
{
    int ca, cb;
    do {
        ca = *a++;
        cb = *b++;
        if (ca >= 'a' && ca <= 'z') {
            ca -= 32;
        }
        if (cb >= 'a' && cb <= 'z') {
            cb -= 32;
        }
    } while (ca && ca == cb);
    return ca - cb;
}

int strncasecmp(const char *a, const char *b, int n)
{
    int ca = 0, cb = 0;
    while (n-- > 0) {
        ca = *a++;
        cb = *b++;
        if (ca >= 'a' && ca <= 'z') {
            ca -= 32;
        }
        if (cb >= 'a' && cb <= 'z') {
            cb -= 32;
        }
        if (!ca || ca != cb) {
            return ca - cb;
        }
    }
    return 0;
}

char *strupr(char *s)
{
    char *p = s;
    while (*p) {
        if (*p >= 'a' && *p <= 'z') {
            *p -= 32;
        }
        p++;
    }
    return s;
}
