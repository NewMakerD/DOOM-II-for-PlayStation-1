// Emacs style mode select   -*- C++ -*- 
//-----------------------------------------------------------------------------
//
// DESCRIPTION:
//	Fixed point arithemtics, implementation.
//	PlayStation: FixedMul is inline MIPS mult/mfhi/mflo.
//
//-----------------------------------------------------------------------------


#ifndef __M_FIXED__
#define __M_FIXED__


//
// Fixed point, 32bit as 16.16.
//
#define FRACBITS		16
#define FRACUNIT		(1<<FRACBITS)

typedef int fixed_t;

static __inline__ fixed_t FixedMul(fixed_t a, fixed_t b)
{
    int lo, hi;
    __asm__ volatile ("mult %2, %3\n\tmflo %0\n\tmfhi %1\n\tnop\n\tnop"
                      : "=r"(lo), "=r"(hi) : "r"(a), "r"(b));
    return (fixed_t)(((unsigned)lo >> 16) | ((unsigned)hi << 16));
}

fixed_t FixedDiv	(fixed_t a, fixed_t b);
fixed_t FixedDiv2	(fixed_t a, fixed_t b);



#endif
