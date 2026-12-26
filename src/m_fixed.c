/* m_fixed.c - FixedDiv for the PlayStation (no FPU, no 64-bit divide) */
#include "doomtype.h"
#include "i_system.h"
#include "m_fixed.h"

/* trunc((a << 16) / b), exactly what id's FixedDiv2 produces for |a/b| < 2^15 */
fixed_t FixedDiv2(fixed_t a, fixed_t b)
{
    unsigned ua, ub, q, r, carry;
    int negative = (a ^ b) < 0;
    int i;

    ua = a < 0 ? (unsigned)-a : (unsigned)a;
    ub = b < 0 ? (unsigned)-b : (unsigned)b;
    if (ub == 0) {
        return negative ? MININT : MAXINT;
    }
    if (ua < 0x8000) {
        q = (ua << 16) / ub;
    } else if (ub < 0x10000) {
        /* integer part, then 16 fraction bits from the remainder (fits in 32 bits) */
        q = (ua / ub) << 16;
        r = ua % ub;
        q += (r << 16) / ub;
    } else {
        q = ua / ub;
        r = ua % ub;
        for (i = 0; i < 16; i++) {
            carry = r >> 31;
            r <<= 1;
            q <<= 1;
            if (carry || r >= ub) {
                r -= ub;
                q |= 1;
            }
        }
    }
    return negative ? -(fixed_t)q : (fixed_t)q;
}

fixed_t FixedDiv(fixed_t a, fixed_t b)
{
    unsigned ua = a < 0 ? (unsigned)-a : (unsigned)a;
    unsigned ub = b < 0 ? (unsigned)-b : (unsigned)b;
    if ((ua >> 14) >= ub) {
        return (a ^ b) < 0 ? MININT : MAXINT;
    }
    return FixedDiv2(a, b);
}
