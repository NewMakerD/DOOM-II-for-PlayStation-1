"""adpcm: Doom DMX sounds -> PlayStation SPU ADPCM (16 bytes per 28 samples)."""
import struct

import numpy as np

ADPCM_POS = (0, 60, 115, 98, 122)
ADPCM_NEG = (0, 0, -52, -55, -60)


def decode_dmx(data):
    """Returns (rate, float samples in -1..1)."""
    fmt, rate, count = struct.unpack_from("<HHI", data, 0)
    raw = np.frombuffer(data[8:8 + count], dtype=np.uint8).astype(np.float64)
    if len(raw) > 32:
        raw = raw[16:-16]                      # DMX pads 16 bytes at both ends
    return rate, (raw - 128.0) / 128.0


def resample(samples, rate_in, rate_out):
    if rate_in == rate_out or len(samples) == 0:
        return samples
    from fractions import Fraction
    from scipy.signal import resample_poly
    frac = Fraction(rate_out, rate_in).limit_denominator(64)
    return resample_poly(samples, frac.numerator, frac.denominator)


def trim_silence(samples, threshold=1.0 / 128):
    """Drop trailing near-silence (keeps the attack untouched)."""
    if len(samples) == 0:
        return samples
    loud = np.nonzero(np.abs(samples) > threshold)[0]
    if len(loud) == 0:
        return samples[:28]
    return samples[:loud[-1] + 1]


def encode(samples_float, loop=False):
    """Encode float samples (-1..1) to SPU ADPCM. A silent block comes first (the SPU's start latch)."""
    samples = np.clip(np.round(np.asarray(samples_float) * 32767.0), -32768, 32767).astype(np.int64)
    out = bytearray(16)
    old = older = 0
    n = len(samples)
    blocks = max(1, (n + 27) // 28)
    for b in range(blocks):
        block = list(samples[b * 28:(b + 1) * 28])
        block += [0] * (28 - len(block))
        best = None
        for f in range(5):
            pos, neg = ADPCM_POS[f], ADPCM_NEG[f]
            o, oo = old, older
            max_res = 0
            for x in block:
                pred = (o * pos + oo * neg + 32) >> 6
                res = abs(x - pred)
                if res > max_res:
                    max_res = res
                oo, o = o, x
            shift = 12
            while shift > 0 and max_res > 7 * (1 << (12 - shift)):
                shift -= 1
            step = 1 << (12 - shift)
            o, oo = old, older
            err = 0
            nibbles = []
            for x in block:
                pred = (o * pos + oo * neg + 32) >> 6
                t = int(round((x - pred) / step))
                t = max(-8, min(7, t))
                s = max(-32768, min(32767, t * step + pred))
                err += (x - s) * (x - s)
                oo, o = o, s
                nibbles.append(t & 15)
            if best is None or err < best[0]:
                best = (err, f, shift, nibbles, o, oo)
        _, f, shift, nibbles, old, older = best
        if loop:
            flags = 0x02 | (0x04 if b == 0 else 0) | (0x01 if b == blocks - 1 else 0)
        else:
            flags = 0x01 if b == blocks - 1 else 0x00
        out.append((shift & 0x0F) | (f << 4))
        out.append(flags)
        for k in range(0, 28, 2):
            out.append(nibbles[k] | (nibbles[k + 1] << 4))
    return bytes(out)


def spu_pitch(rate):
    return min(0x3FFF, int(round(rate * 4096 / 44100)))
