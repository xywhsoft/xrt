/* XRT optional CP936 scalar codec. No allocation, locale or system code page.
 * Return 0 on invalid/incomplete input or an unrepresentable scalar.
 * Output remains untouched on failure. The caller supplies up to two bytes. */
#ifndef XCP936_H
#define XCP936_H
#include <stddef.h>
#include <stdint.h>
#include "xcp936_table.h"

static inline size_t xcp936Decode(const unsigned char *p, size_t n, uint32_t *scalar)
{
    if (!p || !n || !scalar) return 0;
    if (*p <= 0x80) {
        *scalar = *p == 0x80 ? 0x20ac : *p;
        return 1;
    }
    if (*p == 0xff || n < 2 || p[1] < 0x40 || p[1] == 0x7f || p[1] == 0xff)
        return 0;
    unsigned index = (*p - 0x81u) * 190u + p[1] - 0x40u - (p[1] > 0x7f);
    uint32_t ch = xcp936_decode_table[index];
    if (!ch) return 0;
    *scalar = ch;
    return 2;
}

static inline size_t xcp936Encode(uint32_t scalar, unsigned char *out, size_t capacity)
{
    if (!out || !capacity) return 0;
    if (scalar < 128 || scalar == 0x20ac) {
        out[0] = scalar < 128 ? (unsigned char)scalar : 0x80;
        return 1;
    }
    if (capacity < 2 || scalar > 0xffff) return 0;
    unsigned code;
    if (scalar >= 0x4e00 && scalar <= 0x9fa5) {
        code = xcp936_cjk[scalar - 0x4e00];
    } else {
        size_t lo = 0, count = sizeof(xcp936_other)/sizeof(*xcp936_other)/2, hi = count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo)/2;
            if (xcp936_other[mid*2] < scalar) lo = mid + 1;
            else hi = mid;
        }
        if (lo == count || xcp936_other[lo*2] != scalar) return 0;
        code = xcp936_other[lo*2+1];
    }
    out[0] = (unsigned char)(code >> 8);
    out[1] = (unsigned char)code;
    return 2;
}
#endif
