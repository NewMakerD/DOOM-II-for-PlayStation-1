"""gmmusic: Doom's MUS songs for the PlayStation SPU with General MIDI instruments from a SoundFont.

The songs are played as General MIDI: every MUS channel plays its GM program, channel 15 plays the
standard drum kit. The instruments come from a SoundFont 2 bank (GeneralUser GS by S. Christian
Collins, see soundfont/LICENSE.txt). For every song only what it plays is converted:

* per program, the SoundFont zones its notes hit (the loudest layer at the velocity the song uses);
  when an instrument has more zones than the budget allows, a few are kept and stretched over the
  neighbouring keys;
* per drum note, its zone of the standard kit.

A zone's sample is resampled to a rate that keeps its audible bandwidth (the SoundFont's static
low-pass filter is applied first), its loop is fitted to whole SPU ADPCM blocks by choosing the exact
storage rate (the player corrects the pitch), long samples get a shorter loop of whole periods with a
cross-fade, and one-shot sounds are cut with a fade. The SoundFont volume envelope becomes the SPU
ADSR. Everything is SPU ADPCM loaded with the level, so nothing is streamed from the CD while a song
plays.

bank_for() returns the table for the player (RAM, i_music.c) and the sample data (SPU RAM at a fixed
address).
"""
import math
import pickle
import struct
from collections import Counter, defaultdict
from pathlib import Path

import numpy as np
from scipy.signal import lfilter

import adpcm

BANK_MAGIC = b"MUSG"
TICK_RATE = 140.0

# zone flags (player)
ZF_DRUM = 0x01            # one shot: note off is ignored
ZF_SCALED = 0x02          # pitch follows the key by `scale` percent around `rootkey`

ZONE_STRUCT = struct.Struct("<IhHHHbBBBBB")       # 18 bytes, padded to 20
ZONE_SIZE = 20
REGION_STRUCT = struct.Struct("<BBH")              # keylo, keyhi, zone

GEN_DEFAULTS = {8: 13500, 9: 0, 17: 0, 33: -12000, 34: -12000, 35: -12000, 36: -12000, 37: 0, 38: -12000,
                39: 0, 40: 0, 48: 0, 51: 0, 52: 0, 54: 0, 56: 100, 57: 0, 58: -1,
                0: 0, 1: 0, 2: 0, 3: 0, 4: 0, 12: 0, 45: 0, 50: 0,
                11: 0, 25: -12000, 26: -12000, 27: -12000, 28: -12000, 29: 0, 30: -12000, 32: 0}
# generators that are not added at preset level (SF2 2.01, 8.5)
NOT_PRESET = {0, 1, 2, 3, 4, 12, 45, 50, 46, 47, 53, 54, 57, 58, 43, 44, 41}
EMU_ATTENUATION = 0.4     # initialAttenuation as the EMU8000 / FluidSynth apply it

# quality steps, from the best to the smallest
QUALITY_STEPS = [
    dict(rate=16000, drum_rate=22050, pre=0.45, loop=0.30, oneshot=1.0, cymbal=1.4, zmax=4),
    dict(rate=14000, drum_rate=18900, pre=0.40, loop=0.25, oneshot=0.85, cymbal=1.2, zmax=4),
    dict(rate=12000, drum_rate=16000, pre=0.32, loop=0.22, oneshot=0.75, cymbal=1.05, zmax=3),
    dict(rate=11025, drum_rate=14000, pre=0.26, loop=0.18, oneshot=0.65, cymbal=0.9, zmax=3),
    dict(rate=10000, drum_rate=12000, pre=0.22, loop=0.15, oneshot=0.55, cymbal=0.8, zmax=3),
    dict(rate=9000, drum_rate=11025, pre=0.18, loop=0.12, oneshot=0.48, cymbal=0.7, zmax=2),
    dict(rate=8000, drum_rate=10000, pre=0.15, loop=0.10, oneshot=0.42, cymbal=0.6, zmax=2),
    dict(rate=7000, drum_rate=9000, pre=0.12, loop=0.08, oneshot=0.36, cymbal=0.5, zmax=2),
    dict(rate=6000, drum_rate=8000, pre=0.10, loop=0.07, oneshot=0.30, cymbal=0.42, zmax=2),
]

CYMBALS = {49, 51, 52, 53, 55, 57, 59}

# loudness of the songs at the default music volume (8 of 15)
TARGET_RMS_DB = -25.0          # songs are moved 70% of the way towards this level
MAX_PEAK = 0.58                # robust peak at the default volume (about full scale at 15)


# ------------------------------------------------------------------------------------------ SoundFont
def _chunks(data, pos, end):
    out = []
    while pos + 8 <= end:
        cid = data[pos:pos + 4]
        size = struct.unpack_from("<I", data, pos + 4)[0]
        out.append((cid, pos + 8, size))
        pos += 8 + size + (size & 1)
    return out


class SoundFont:
    def __init__(self, path):
        data = Path(path).read_bytes()
        if data[:4] != b"RIFF" or data[8:12] != b"sfbk":
            raise ValueError(f"{path}: not a SoundFont 2 file")
        lists = {}
        for cid, off, size in _chunks(data, 12, len(data)):
            if cid == b"LIST":
                lists[data[off:off + 4]] = {c: (o, s) for c, o, s in _chunks(data, off + 4, off + size)}
        so, ss = lists[b"sdta"][b"smpl"]
        self.smpl = np.frombuffer(data, dtype="<i2", count=ss // 2, offset=so)
        pdta = lists[b"pdta"]

        def records(name, fmt):
            o, s = pdta[name]
            st = struct.Struct(fmt)
            return [st.unpack_from(data, o + i * st.size) for i in range(s // st.size)]

        phdr = records(b"phdr", "<20sHHHIII")
        pbag = records(b"pbag", "<HH")
        pgen = records(b"pgen", "<HH")
        inst = records(b"inst", "<20sH")
        ibag = records(b"ibag", "<HH")
        igen = records(b"igen", "<HH")
        shdr = records(b"shdr", "<20sIIIIIBbHH")

        def zones_of(bags, gens, b0, b1):
            zones = []
            for b in range(b0, b1):
                z = {}
                for g in range(bags[b][0], bags[b + 1][0]):
                    oper, amount = gens[g]
                    if oper in (43, 44):
                        z[oper] = (amount & 0xFF, amount >> 8)
                    elif oper in (41, 53):
                        z[oper] = amount
                    else:
                        z[oper] = amount - 0x10000 if amount >= 0x8000 else amount
                zones.append(z)
            return zones

        self.instruments = []
        for i in range(len(inst) - 1):
            zones = zones_of(ibag, igen, inst[i][1], inst[i + 1][1])
            glob = zones.pop(0) if zones and 53 not in zones[0] else {}
            self.instruments.append(dict(name=_name(inst[i][0]), glob=glob, zones=zones))
        self.presets = {}
        for i in range(len(phdr) - 1):
            zones = zones_of(pbag, pgen, phdr[i][3], phdr[i + 1][3])
            glob = zones.pop(0) if zones and 41 not in zones[0] else {}
            self.presets[(phdr[i][2], phdr[i][1])] = dict(name=_name(phdr[i][0]), glob=glob, zones=zones)
        self.samples = [dict(name=_name(s[0]), start=s[1], end=s[2], loopstart=s[3], loopend=s[4], rate=s[5],
                             pitch=s[6], corr=s[7], link=s[8], type=s[9]) for s in shdr[:-1]]

    def preset_name(self, bank, prog):
        p = self.presets.get((bank, prog))
        return p["name"] if p else "?"

    def resolve(self, bank, prog, key, vel):
        """Zones sounding for key/vel: dicts with sample index, merged generators and key range."""
        pre = self.presets.get((bank, prog))
        if pre is None and bank == 128:
            pre = self.presets.get((128, 0))
        if pre is None:
            pre = self.presets.get((0, prog))
        if pre is None:
            return []
        out = []
        for pz in pre["zones"]:
            pr = pz.get(43, pre["glob"].get(43, (0, 127)))
            pv = pz.get(44, pre["glob"].get(44, (0, 127)))
            if not (pr[0] <= key <= pr[1] and pv[0] <= vel <= pv[1]) or 41 not in pz:
                continue
            ins = self.instruments[pz[41]]
            for iz in ins["zones"]:
                ir = iz.get(43, ins["glob"].get(43, (0, 127)))
                iv = iz.get(44, ins["glob"].get(44, (0, 127)))
                if not (ir[0] <= key <= ir[1] and iv[0] <= vel <= iv[1]):
                    continue
                g = dict(GEN_DEFAULTS)
                g.update({k: v for k, v in ins["glob"].items() if k not in (43, 44)})
                g.update({k: v for k, v in iz.items() if k not in (43, 44)})
                pg = {k: v for k, v in pre["glob"].items()}
                pg.update(pz)
                for k, v in pg.items():
                    if k not in NOT_PRESET:
                        g[k] = g.get(k, 0) + v
                out.append(dict(sample=iz[53], gens=g, keys=(max(pr[0], ir[0]), min(pr[1], ir[1])),
                                vels=(max(pv[0], iv[0]), min(pv[1], iv[1]))))
        return out

    def zone_pcm(self, zone):
        """(float samples, rate, loop (start, end) or None) of a zone, address offsets applied."""
        s = self.samples[zone["sample"]]
        g = zone["gens"]
        start = s["start"] + g[0] + 32768 * g[4]
        end = s["end"] + g[1] + 32768 * g[12]
        ls = s["loopstart"] + g[2] + 32768 * g[45] - start
        le = s["loopend"] + g[3] + 32768 * g[50] - start
        start = max(0, start)
        end = max(start + 1, min(len(self.smpl), end))
        pcm = self.smpl[start:end].astype(np.float64) / 32768.0
        loop = None
        if (g[54] & 1) and 0 <= ls < le <= len(pcm) and le - ls >= 2:
            loop = (ls, le)
        return pcm, s["rate"], loop


def _name(raw):
    return raw.split(b"\0")[0].decode("latin-1").strip()


def tc2s(tc):
    return 2.0 ** (tc / 1200.0)


def note_freq(note):
    return 440.0 * 2.0 ** ((note - 69.0) / 12.0)


# ------------------------------------------------------------------------------------------ songs
def mus_events(data):
    """(type, channel, a, b) for every event of a MUS score."""
    sig, score_len, score_start = struct.unpack_from("<4sHH", data, 0)
    if sig != b"MUS\x1a":
        raise ValueError("not a MUS lump")
    pos, end = score_start, min(len(data), score_start + score_len)
    while pos < end:
        ev = data[pos]
        pos += 1
        typ, ch = (ev >> 4) & 7, ev & 15
        a = b = None
        if typ == 0:
            a = data[pos] & 0x7F
            pos += 1
        elif typ == 1:
            a = data[pos]
            pos += 1
            if a & 0x80:
                b = data[pos] & 0x7F
                pos += 1
            a &= 0x7F
        elif typ in (2, 3, 7):
            a = data[pos]
            pos += 1
        elif typ == 4:
            a, b = data[pos], data[pos + 1]
            pos += 2
        elif typ == 6:
            return
        yield typ, ch, a, b
        if ev & 0x80:
            while data[pos] & 0x80:
                pos += 1
            pos += 1


def mus_usage(data):
    """{('m', program) or ('d', kit): Counter((note, velocity))} of the notes a song plays."""
    program = [0] * 16
    vel = [127] * 16
    use = defaultdict(Counter)
    for typ, ch, a, b in mus_events(data):
        if typ == 1:
            if b is not None:
                vel[ch] = b
            use[("d" if ch == 15 else "m", program[ch])][(a, vel[ch])] += 1
        elif typ == 4 and a == 0:
            program[ch] = b & 0x7F
    return use


def median_velocity(counter):
    vals = sorted((v, c) for (n, v), c in counter.items())
    total = sum(c for _, c in vals)
    acc = 0
    for v, c in vals:
        acc += c
        if acc * 2 >= total:
            return v
    return 100


# ------------------------------------------------------------------------------------------ signal
def lowpass(x, cutoff, rate, q_cb, periodic_from=None):
    """SoundFont style resonant 2-pole low-pass (RBJ biquad). periodic_from: loop start, the loop
    (to the end of x) is filtered in its steady state so that it stays seamless."""
    if cutoff >= rate * 0.45:
        return x
    q = max(0.5, 10.0 ** (q_cb / 200.0) / math.sqrt(2.0))
    w0 = 2.0 * math.pi * cutoff / rate
    alpha = math.sin(w0) / (2.0 * q)
    cw = math.cos(w0)
    b = np.array([(1 - cw) / 2, 1 - cw, (1 - cw) / 2])
    a = np.array([1 + alpha, -2 * cw, 1 - alpha])
    if periodic_from is None:
        return lfilter(b, a, x)
    loop = x[periodic_from:]
    reps = max(2, int(math.ceil(0.25 * rate / max(1, len(loop)))) + 1)
    y = lfilter(b, a, np.concatenate([x] + [loop] * reps))
    n = len(loop)
    return np.concatenate([y[:periodic_from], y[len(y) - n:]])


def kaiser_sinc_resample(x, positions, ratio, zero_crossings=14):
    """x (unit spacing) evaluated at real positions with a windowed sinc low-pass for the output
    rate ratio (output rate / input rate)."""
    cutoff = min(1.0, ratio) * 0.94
    half = int(math.ceil(zero_crossings / cutoff))
    beta = 8.0
    out = np.empty(len(positions))
    offs = np.arange(-half + 1, half + 1)
    n = len(x)
    i0b = np.i0(beta)
    for c in range(0, len(positions), 2048):
        p = positions[c:c + 2048]
        base = np.floor(p).astype(np.int64)
        idx = base[:, None] + offs[None, :]
        d = p[:, None] - idx
        u = np.clip(d / half, -1.0, 1.0)
        w = cutoff * np.sinc(cutoff * d) * np.i0(beta * np.sqrt(1.0 - u * u)) / i0b
        vals = np.where((idx >= 0) & (idx < n), x[np.clip(idx, 0, n - 1)], 0.0)
        out[c:c + 2048] = (vals * w).sum(axis=1)
    return out


def bandwidth(x, rate, keep=0.9995):
    """Frequency below which `keep` of the energy of the first half second lies."""
    seg = x[:int(rate * 0.5)]
    if len(seg) < 64:
        return rate / 2
    spec = np.abs(np.fft.rfft(seg * np.hanning(len(seg)))) ** 2
    cum = np.cumsum(spec)
    if cum[-1] <= 0:
        return rate / 2
    k = int(np.searchsorted(cum, keep * cum[-1]))
    return k * rate / len(seg)


def rms(x):
    return float(np.sqrt(np.mean(x * x))) if len(x) else 0.0


# ------------------------------------------------------------------------------------------ ADPCM
def encode_adpcm(samples, loop_start):
    """SPU ADPCM after a silent block; loop_start (multiple of 28) makes a loop to the end."""
    pcm = np.clip(np.round(np.asarray(samples) * 32767.0), -32768, 32767).astype(np.int64)
    blocks = max(1, (len(pcm) + 27) // 28)
    out = bytearray(16)
    old = older = 0
    loop_block = None if loop_start is None else loop_start // 28
    pos_tab, neg_tab = adpcm.ADPCM_POS, adpcm.ADPCM_NEG
    data = [int(x) for x in pcm] + [0] * (blocks * 28 - len(pcm))
    for b in range(blocks):
        block = data[b * 28:(b + 1) * 28]
        best = None
        for f in range(5):
            pos, neg = pos_tab[f], neg_tab[f]
            o, oo = old, older
            max_res = 0
            for x in block:
                r = x - ((o * pos + oo * neg + 32) >> 6)
                if r < 0:
                    r = -r
                if r > max_res:
                    max_res = r
                oo, o = o, x
            shift = 12
            while shift > 0 and max_res > 7 * (1 << (12 - shift)):
                shift -= 1
            for sh in (shift, shift - 1) if shift > 0 else (shift,):
                step = 1 << (12 - sh)
                half = step >> 1
                o, oo = old, older
                err = 0
                nib = []
                for x in block:
                    pred = (o * pos + oo * neg + 32) >> 6
                    d = x - pred
                    t = (d + half) // step if d >= 0 else -((-d + half) // step)
                    if t > 7:
                        t = 7
                    elif t < -8:
                        t = -8
                    s = t * step + pred
                    if s > 32767:
                        s = 32767
                    elif s < -32768:
                        s = -32768
                    err += (x - s) * (x - s)
                    oo, o = o, s
                    nib.append(t & 15)
                if best is None or err < best[0]:
                    best = (err, f, sh, nib, o, oo)
        _, f, sh, nib, old, older = best
        if loop_block is None:
            flags = 0x01 if b == blocks - 1 else 0x00
        else:
            flags = 0x00 if b < loop_block else 0x02
            if b == loop_block:
                flags |= 0x04
            if b == blocks - 1:
                flags |= 0x01
        out.append((sh & 0x0F) | (f << 4))
        out.append(flags)
        for k in range(0, 28, 2):
            out.append(nib[k] | (nib[k + 1] << 4))
    return bytes(out)


# ------------------------------------------------------------------------------------------ envelopes
def attack_bits(seconds):
    """SPU linear attack (shift, step) that rises 0..max in about `seconds`."""
    target = max(seconds, 1e-5) * 44100.0
    best = None
    for shift in range(32):
        for st in range(4):
            inc = 7 - st
            if shift < 11:
                samples = 32767.0 / (inc * (1 << (11 - shift)))
            else:
                samples = 32767.0 * (1 << (shift - 11)) / inc
            err = abs(math.log(max(samples, 1.0) / max(target, 1.0)))
            if best is None or err < best[0]:
                best = (err, shift, st)
    return best[1], best[2]


def exp_shift(db_per_second, maximum):
    """SPU exponential decrease shift (step -8) that falls `db_per_second`."""
    if db_per_second <= 0:
        return maximum
    s = math.log2(191532.0 / db_per_second)
    return int(max(0, min(maximum, round(s))))


def make_adsr(g, key, natural_db_s=0.0, drum=False):
    """SPU ADSR1/ADSR2 from a zone's SoundFont volume envelope. natural_db_s: decay of the original
    sample that the shortened loop no longer contains."""
    attack = tc2s(g[34])
    hold = tc2s(g[35] + g[39] * (60 - key))
    decay = tc2s(g[36] + g[40] * (60 - key))
    sustain_db = max(0.0, g[37] / 10.0)
    release = tc2s(g[38])
    ash, ast = attack_bits(attack)
    slope = 96.0 / max(decay, 1e-3)              # dB per second while decaying
    if sustain_db >= 40.0:
        # falls to silence: skip the decay phase and fall in the sustain phase (any rate). The SPU takes
        # one decay step before it compares the level with the sustain level, so the decay is slow.
        sl = 15
        dsh = 15
        total = slope + natural_db_s
        if hold > 1.0 and total < 6.0:
            total = natural_db_s + slope * 0.5
        ssh = exp_shift(total, 31)
        sus_mode, sus_dir = 1, 1
    else:
        level = 10.0 ** (-sustain_db / 20.0)
        sl = int(max(0, min(15, round(level * 16.0) - 1)))
        # no decay at the top level (see above); a faster decay than shift 4 would overshoot
        dsh = 15 if sl == 15 else max(4, exp_shift(slope, 15))
        if natural_db_s > 0.5:
            ssh = exp_shift(natural_db_s, 31)
            sus_mode, sus_dir = 1, 1
        else:
            ssh = 31
            sus_mode, sus_dir = 0, 1
    rsh = exp_shift(96.0 / max(release, 1e-3), 31)
    if drum:
        rsh = max(rsh, 20)
    adsr1 = (0 << 15) | (ash << 10) | (ast << 8) | (dsh << 4) | sl
    adsr2 = (sus_mode << 15) | (sus_dir << 14) | (ssh << 8) | (0 << 6) | (1 << 5) | rsh
    return adsr1, adsr2


# ------------------------------------------------------------------------------------------ samples
def oneshot_limit(g, key, q, drum, drum_note):
    """Longest part of a one-shot sound to keep (seconds)."""
    if drum:
        if drum_note in CYMBALS:
            limit = q["cymbal"]
        elif drum_note == 46:
            limit = min(q["cymbal"], 0.8)
        else:
            limit = min(q["cymbal"], 0.6)
    else:
        limit = q["oneshot"]
    # the volume envelope may end the sound earlier
    if g[37] / 10.0 >= 40.0:
        env_end = tc2s(g[34]) + tc2s(g[35]) + tc2s(g[36] + g[40] * (60 - key)) * 60.0 / 96.0
        limit = min(limit, max(0.05, env_end))
    return round(limit, 3)


def prepare_sample(pcm, r0, loop, native_note, g, key, q, drum, drum_note=None):
    """Resample and shape one zone. Returns (float samples, storage rate, loop start or None,
    natural decay in dB/s that the player has to add)."""
    x = pcm
    # static low-pass of the zone (plus the slow part of the modulation envelope)
    fc = g[8]
    if g[11] > 0:
        a, h, d = tc2s(g[26]), tc2s(g[27]), tc2s(g[28] + g[32] * (60 - key))
        sus = 1.0 - min(1000, max(0, g[29])) / 1000.0
        t = 0.25
        env = 1.0 if t < a + h else max(sus, 1.0 - (t - a - h) / max(d, 1e-3))
        fc += g[11] * env
    cutoff = 8.176 * 2.0 ** (fc / 1200.0)

    max_rate = q["drum_rate"] if drum else q["rate"]
    if drum or loop is None:
        # one shot
        x = lowpass(x, cutoff, r0, g[9])
        limit = oneshot_limit(g, key, q, drum, drum_note)
        n = len(x)
        loud = np.nonzero(np.abs(x) > 10 ** (-50 / 20.0))[0]
        if len(loud):
            n = min(n, loud[-1] + 1)
        n = min(n, int(limit * r0))
        x = x[:max(1, n)]
        rate = min(r0, max_rate, max(6000.0, 2.2 * bandwidth(x, r0)))
        rate = float(int(rate))
        positions = np.arange(int(len(x) * rate / r0)) * (r0 / rate)
        y = kaiser_sinc_resample(x, positions, rate / r0)
        fade = min(len(y), max(int(0.25 * len(y)), 8)) if len(x) < len(pcm) else min(len(y), 16)
        if fade:
            y[-fade:] *= np.linspace(1.0, 0.0, fade) ** 1.5
        return y, rate, None, 0.0

    ls, le = loop
    x = lowpass(x[:le], cutoff, r0, g[9], periodic_from=ls)
    rate_t = min(r0, max_rate, max(6000.0, 2.2 * bandwidth(x, r0)))
    f0 = note_freq(native_note)
    loop_len = le - ls
    keep_loop = ls <= q["pre"] * r0 * 1.15 and loop_len <= q["loop"] * r0 * 1.6
    natural = 0.0
    if keep_loop:
        # the SoundFont's own loop, fitted to whole ADPCM blocks through the storage rate
        reps = 1
        while loop_len * reps * rate_t / r0 < 20:
            reps += 1
        m = max(1, int(round(loop_len * reps * rate_t / (r0 * 28.0))))
        rate = 28.0 * m * r0 / (loop_len * reps)
        ext = np.concatenate([x[:le]] + [x[ls:le]] * (reps + int(math.ceil(240.0 / loop_len)) + 1))
        i_s = int(math.ceil(ls * rate / r0))
        start_pos = ls - i_s * r0 / rate
        total = i_s + 28 * m
        positions = start_pos + np.arange(total) * (r0 / rate)
        y = kaiser_sinc_resample(ext, positions, rate / r0)
        loop_start = i_s
    else:
        # a shorter loop of whole periods near the end of the allowed part, with a cross-fade
        lp = max(q["loop"], 3.0 / f0)
        k = max(1, int(round(lp * f0)))
        m = max(1, int(round(rate_t * k / (28.0 * f0))))
        rate = 28.0 * m * f0 / k
        lin = k * r0 / f0                                  # loop length in input samples
        xfade_in = max(r0 / f0 * 1.0, 0.004 * r0)
        e_hi = min(le, q["pre"] * r0 + lin)
        e_lo = max(lin + xfade_in + 2, e_hi - 0.12 * r0)
        if e_hi <= e_lo:
            e_hi = min(le, lin + xfade_in + 2 + 0.05 * r0)
            e_lo = lin + xfade_in + 2
        if e_hi > len(x):
            e_hi = len(x)
        cands = np.arange(int(e_lo), int(e_hi))
        if len(cands) == 0:
            cands = np.array([int(min(len(x), max(lin + xfade_in + 2, e_hi)))])
        w = int(max(8, xfade_in))
        jj = np.arange(-w, 0)
        best_e, best_err = cands[-1], None
        xpos = np.arange(len(x))
        for c0 in range(0, len(cands), 512):
            cc = cands[c0:c0 + 512]
            a_idx = np.clip(cc[:, None] + jj[None, :], 0, len(x) - 1)
            a = x[a_idx]
            bpos = np.clip(cc[:, None] - lin + jj[None, :], 0, len(x) - 1.001)
            b = np.interp(bpos, xpos, x)
            err = np.sum((a - b) ** 2, axis=1) / (np.sum(a * a, axis=1) + np.sum(b * b, axis=1) + 1e-9)
            # prefer later positions a little (more of the attack kept)
            err = err * (1.0 + 0.15 * (cands[-1] - cc) / max(1.0, cands[-1] - cands[0] + 1))
            i = int(np.argmin(err))
            if best_err is None or err[i] < best_err:
                best_err, best_e = float(err[i]), int(cc[i])
        e = float(best_e)
        s = e - lin
        i_s = int(math.floor(s * rate / r0))
        start_pos = s - i_s * r0 / rate
        total = i_s + 28 * m
        positions = start_pos + np.arange(total) * (r0 / rate)
        y = kaiser_sinc_resample(x, positions, rate / r0)
        loop_start = i_s
        # flatten the loop's level (the player continues the decay) and cross-fade its end into
        # the samples before its start (the same phase: the loop holds whole periods)
        period = max(2, int(round(rate / f0)))
        seg = y[max(0, i_s - period):total]
        if len(seg) > 4 * period:
            t_end = total - period
            r_a = rms(y[i_s:i_s + period])
            r_b = rms(y[t_end:total])
            if r_a > 1e-6 and r_b > 1e-6:
                db = max(-12.0, min(12.0, 20.0 * math.log10(r_a / r_b)))
                dur = (total - i_s) / rate
                natural = db / dur if db > 0 else 0.0
                frac = np.minimum(1.0, np.arange(total - i_s) / max(1, total - i_s - period))
                y[i_s:total] *= 10.0 ** (db * frac / 20.0)
        xf = min(int(xfade_in * rate / r0) + 2, i_s, (total - i_s) // 2)
        if xf > 1:
            wgt = np.linspace(0.0, 1.0, xf + 1)[1:]
            tail = y[total - xf:total].copy()
            head = y[i_s - xf:i_s]
            y[total - xf:total] = tail * (1.0 - wgt) + head * wgt
    # whole blocks before the loop: pad the start with silence
    pad = (-loop_start) % 28
    if pad:
        y = np.concatenate([np.zeros(pad), y])
        loop_start += pad
    return y, rate, loop_start, min(natural, 30.0)



# ------------------------------------------------------------------------------------------ preview
# A model of the player (i_music.c) on the SPU, used to measure each song's loudness and to write
# preview WAV files: ADPCM decoding, pitch, the ADSR envelope, GM volume curves and 16 voices.
ADPCM_POS = (0, 60, 115, 98, 122)
ADPCM_NEG = (0, 0, -52, -55, -60)
PITCHTAB = [int(round(4096 * 2 ** (i / 384.0))) for i in range(384)]
SQTAB = [(i * i * 32767) // (127 * 127) for i in range(128)]
MUS_LEVEL = 0x3000
MUS_VOICES = 16
PREVIEW_VERSION = 2


def decode_spu_adpcm(blob, offset):
    """(float samples, loop start or None) of the ADPCM sample at blob[offset:]."""
    out = []
    old = older = 0
    pos = offset
    loop_start = None
    nblock = 0
    while pos + 16 <= len(blob):
        hdr, flags = blob[pos], blob[pos + 1]
        shift, filt = hdr & 15, min(4, (hdr >> 4) & 7)
        f0, f1 = ADPCM_POS[filt], ADPCM_NEG[filt]
        if flags & 0x04:
            loop_start = nblock * 28
        for k in range(14):
            byte = blob[pos + 2 + k]
            for nib in (byte & 15, byte >> 4):
                t = nib - 16 if nib >= 8 else nib
                s = ((t << 12) >> shift) + ((old * f0 + older * f1 + 32) >> 6)
                s = max(-32768, min(32767, s))
                older, old = old, s
                out.append(s)
        nblock += 1
        pos += 16
        if flags & 0x01:
            if not flags & 0x02:
                loop_start = None
            break
    return np.array(out, dtype=np.float64) / 32768.0, loop_start


def parse_bank(table):
    nz, nr = struct.unpack_from("<HH", table, 4)
    progstart = struct.unpack_from("<129H", table, 8)
    songgain = struct.unpack_from("<H", table, 8 + 258)[0]
    drumzone = struct.unpack_from("<128h", table, 8 + 260)
    off = 8 + 260 + 256
    regions = [REGION_STRUCT.unpack_from(table, off + 4 * i) for i in range(nr)]
    off += 4 * nr
    zones = []
    for i in range(nz):
        f = ZONE_STRUCT.unpack_from(table, off + ZONE_SIZE * i)
        zones.append(dict(addr=f[0], ref32=f[1], gain=f[2], adsr1=f[3], adsr2=f[4], pan=f[5], flags=f[6],
                          excl=f[7], rootkey=f[8], scale=f[9]))
    return dict(progstart=progstart, songgain=songgain, drumzone=drumzone, regions=regions, zones=zones)


def spu_pitch(note32, ref32):
    d = note32 - ref32
    octave = d // 384
    p = PITCHTAB[d - octave * 384]
    if octave > 0:
        if octave > 2:
            return 0x3FFF
        p <<= octave
    elif octave < 0:
        if octave < -12:
            return 0
        p >>= -octave
    return min(p, 0x3FFF)


def adsr_rates(adsr1, adsr2):
    ash, ast = (adsr1 >> 10) & 31, (adsr1 >> 8) & 3
    dsh, sl = (adsr1 >> 4) & 15, ((adsr1 & 15) + 1) / 16.0
    smode, sdir, ssh, sst = (adsr2 >> 15) & 1, (adsr2 >> 14) & 1, (adsr2 >> 8) & 31, (adsr2 >> 6) & 3
    rmode, rsh = (adsr2 >> 5) & 1, adsr2 & 31
    return dict(inc=(7 - ast) * 2.0 ** (11 - ash) / 32768.0, kd=2.0 ** (-1 - dsh), sl=sl, smode=smode,
                sdir=sdir, ks=(8 - sst) * 2.0 ** (11 - ssh) / 32768.0, kinc=(7 - sst) * 2.0 ** (11 - ssh) / 32768.0,
                rmode=rmode, kr=2.0 ** (-1 - rsh), krl=8 * 2.0 ** (11 - rsh) / 32768.0)


def envelope(r, n_on, n_total, step=1.0):
    """Envelope per output sample (each output sample = `step` SPU ticks at 44.1 kHz)."""
    t = (np.arange(n_total, dtype=np.float64) + 1.0) * step
    env = np.minimum(1.0, t * r["inc"])
    t_att = 1.0 / r["inc"]
    if r["sl"] < 1.0:
        t_dec = t_att + math.log(r["sl"]) / math.log(1.0 - r["kd"])
    else:
        t_dec = t_att
    dec = (t > t_att) & (t <= t_dec)
    env[dec] = (1.0 - r["kd"]) ** (t[dec] - t_att)
    sus = t > t_dec
    lvl = min(1.0, r["sl"]) if r["sl"] < 1.0 else 1.0
    ts = t[sus] - t_dec
    if r["sdir"] == 1 and r["smode"] == 1:
        env[sus] = lvl * (1.0 - r["ks"]) ** ts
    elif r["sdir"] == 1:
        env[sus] = np.maximum(0.0, lvl - r["ks"] * ts)
    else:
        env[sus] = np.minimum(1.0, lvl + r["kinc"] * ts)
    if n_on < n_total:
        lv = env[n_on - 1] if n_on > 0 else 0.0
        tr = t[n_on:] - t[n_on - 1] if n_on > 0 else t[n_on:]
        if r["rmode"]:
            env[n_on:] = lv * (1.0 - r["kr"]) ** tr
        else:
            env[n_on:] = np.maximum(0.0, lv - r["krl"] * tr)
    return env


def song_notes(mus_data, seconds):
    """Note events (dicts: ch, note, on, off, vel, program, bend; times in seconds) and per channel
    timelines of (time, volume, expression, pan)."""
    ch = [dict(program=0, volume=100, pan=64, expr=127, vel=127, bend=0) for _ in range(16)]
    timelines = [[(0.0, 100, 127, 64)] for _ in range(16)]
    notes_on = {}
    events = []
    sig, score_len, score_start = struct.unpack_from("<4sHH", mus_data, 0)
    pos, end = score_start, min(len(mus_data), score_start + score_len)
    tick = 0
    data = mus_data
    while pos < end and tick / TICK_RATE < seconds:
        ev = data[pos]
        pos += 1
        typ, c = (ev >> 4) & 7, ev & 15
        now = tick / TICK_RATE
        if typ == 0:
            note = data[pos] & 0x7F
            pos += 1
            for nn in notes_on.pop((c, note), []):
                nn["off"] = now
        elif typ == 1:
            note = data[pos]
            pos += 1
            if note & 0x80:
                ch[c]["vel"] = data[pos] & 0x7F
                pos += 1
            note &= 0x7F
            nn = dict(ch=c, note=note, on=now, off=None, vel=ch[c]["vel"], program=ch[c]["program"],
                      bend=ch[c]["bend"])
            events.append(nn)
            notes_on.setdefault((c, note), []).append(nn)
        elif typ == 2:
            ch[c]["bend"] = (data[pos] >> 1) - 64
            pos += 1
        elif typ == 3:
            pos += 1
        elif typ == 4:
            a, b = data[pos], min(127, data[pos + 1])
            pos += 2
            key = {0: "program", 3: "volume", 4: "pan", 5: "expr"}.get(a)
            if key:
                ch[c][key] = b
                if key != "program":
                    timelines[c].append((now, ch[c]["volume"], ch[c]["expr"], ch[c]["pan"]))
        elif typ == 6:
            break
        elif typ == 7:
            pos += 1
        if ev & 0x80:
            d = 0
            while True:
                cc = data[pos]
                pos += 1
                d = (d << 7) | (cc & 0x7F)
                if not cc & 0x80:
                    break
            tick += d
    return events, timelines


def render_preview(mus_data, table, blob, base_addr, seconds=60.0, rate=22050, mus_volume=8):
    """Stereo float mix of the song as the player would play it."""
    bank = parse_bank(table)
    songgain = bank["songgain"] or 4096
    samples = {}
    n_total = int(seconds * rate)
    mix = np.zeros((n_total, 2))
    step44 = 44100.0 / rate
    voices = []                     # [end time, start time, released flag time, drum, note index]
    plans = []
    events, timelines = song_notes(mus_data, seconds)
    tl_times = [np.array([t[0] for t in tl]) for tl in timelines]
    for idx, nn in enumerate(events):
        c, note = nn["ch"], nn["note"]
        zi = None
        if c == 15:
            zi = bank["drumzone"][note] if bank["drumzone"][note] >= 0 else None
        else:
            p = nn["program"]
            for r in range(bank["progstart"][p], bank["progstart"][p + 1]):
                lo, hi, z = bank["regions"][r]
                if lo <= note <= hi:
                    zi = z
                    break
        if zi is None or not nn["vel"]:
            continue
        z = bank["zones"][zi]
        if z["addr"] not in samples:
            samples[z["addr"]] = decode_spu_adpcm(blob, z["addr"] - base_addr)
        pcm, ls = samples[z["addr"]]
        if z["flags"] & ZF_SCALED:
            n32 = z["rootkey"] * 32 + ((note - z["rootkey"]) * 32 * z["scale"]) // 100
        else:
            n32 = note * 32
        pitch = spu_pitch(n32 + nn["bend"], z["ref32"]) / 4096.0
        r = adsr_rates(z["adsr1"], z["adsr2"])
        start = nn["on"]
        drum = bool(z["flags"] & ZF_DRUM)
        off = None if drum or nn["off"] is None else nn["off"]
        end = start + 4.0
        if ls is None and pitch > 0:
            end = min(end, start + len(pcm) / (pitch * 44100.0))
        if off is not None:
            end = min(end, off + min(3.0, math.log(32768.0) / max(r["kr"], 1e-9) / 44100.0))
        # voice allocation as the player does it
        voices = [v for v in voices if v[0] > start]
        if len(voices) >= MUS_VOICES:
            def rank(v):
                released = v[2] is not None and v[2] <= start
                return (0 if released else 1 if v[3] else 2, v[1])
            victim = min(voices, key=rank)
            plans[victim[4]]["end"] = start
            voices.remove(victim)
        plan = dict(z=z, pcm=pcm, ls=ls, pitch=pitch, r=r, start=start, off=off, end=end, nn=nn)
        plans.append(plan)
        voices.append([end, start, off, drum, len(plans) - 1])
    for pl in plans:
        z, pcm, ls, nn = pl["z"], pl["pcm"], pl["ls"], pl["nn"]
        i0 = int(pl["start"] * rate)
        i1 = min(n_total, int(pl["end"] * rate))
        n = i1 - i0
        if n <= 0:
            continue
        posr = np.arange(n) * pl["pitch"] * step44
        if ls is not None:
            span = len(pcm) - ls
            over = posr >= len(pcm)
            posr[over] = ls + np.mod(posr[over] - ls, span)
        s = np.interp(posr, np.arange(len(pcm)), pcm, right=0.0)
        n_on = n if pl["off"] is None else max(1, min(n, int((pl["off"] - pl["start"]) * rate)))
        env = envelope(pl["r"], n_on, n, step44)
        # channel volume, expression and pan while the note sounds
        c = nn["ch"]
        times = pl["start"] + np.arange(n) / rate
        seg = np.searchsorted(tl_times[c], times, side="right") - 1
        tl = np.array(timelines[c])[np.maximum(seg, 0)]
        sq = np.array(SQTAB, dtype=np.float64) / 32768.0
        amp = sq[nn["vel"]] * sq[tl[:, 1].astype(int)] * sq[tl[:, 2].astype(int)]
        amp = np.minimum(2.0, amp * z["gain"] / 4096.0 * songgain / 4096.0)
        amp = np.minimum(0x3FFF / 32768.0, amp * MUS_LEVEL / 32768.0 * mus_volume / 15.0) * 2.0
        pan = np.clip(tl[:, 3].astype(int) - 64 + z["pan"], -64, 63)
        left = np.where(pan <= 0, 128, (64 - pan) * 2) / 128.0
        right = np.where(pan >= 0, 128, (64 + pan) * 2) / 128.0
        sig = s * env * amp
        mix[i0:i1, 0] += sig * left
        mix[i0:i1, 1] += sig * right
    return mix


def loudness(mix):
    """(RMS in dBFS, robust peak) of a mix."""
    if not len(mix):
        return -120.0, 0.0
    level = np.sqrt(np.mean(mix ** 2))
    peak = float(np.percentile(np.abs(mix), 99.995))
    return 20.0 * math.log10(level + 1e-9), peak


def write_wav(path, mix, rate=22050):
    import wave
    pcm = np.clip(np.round(mix * 32767), -32768, 32767).astype("<i2")
    with wave.open(str(path), "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm.tobytes())


# ------------------------------------------------------------------------------------------ banks
class GMConverter:
    def __init__(self, sf2_path, cache_dir=None):
        self.sf2_path = Path(sf2_path)
        self.sf = SoundFont(self.sf2_path)
        self.cache_path = Path(cache_dir) / "gmmusic.pkl" if cache_dir else None
        self.cache = {}
        if self.cache_path and self.cache_path.exists():
            try:
                self.cache = pickle.loads(self.cache_path.read_bytes())
            except Exception:
                self.cache = {}
        self.dirty = False
        self.reports = []

    def save_cache(self):
        if self.cache_path and self.dirty:
            self.cache_path.write_bytes(pickle.dumps(self.cache))
            self.dirty = False

    # -- zone choice
    def primary_zone(self, bank, prog, key, vel):
        zones = self.sf.resolve(bank, prog, key, vel)
        best = None
        for z in zones:
            s = self.sf.samples[z["sample"]]
            length = (s["end"] - s["start"]) / max(1, s["rate"])
            if length < 0.004 and not (z["gens"][54] & 1):
                continue
            root = z["gens"][58] if z["gens"][58] >= 0 else s["pitch"]
            score = (z["gens"][48], z["vels"][1] - z["vels"][0], abs(root - key) if bank != 128 else 0)
            if best is None or score < best[0]:
                best = (score, z)
        return best[1] if best else None

    def zone_root(self, z):
        s = self.sf.samples[z["sample"]]
        return z["gens"][58] if z["gens"][58] >= 0 else s["pitch"]

    def plan_program(self, prog, counter, q):
        """[(keylo, keyhi, zone, mean key)] for a melodic program."""
        vel = median_velocity(counter)
        notes = Counter()
        for (n, v), c in counter.items():
            notes[n] += c
        natural = {}
        for n in notes:
            z = self.primary_zone(0, prog, n, vel)
            if z is not None:
                natural.setdefault((z["sample"], self.zone_root(z), z["keys"]), (z, []))[1].append(n)
        if not natural:
            return []
        cands = list(natural.values())
        if len(cands) > q["zmax"]:
            roots = [self.zone_root(z) for z, _ in cands]
            best = None
            import itertools
            for combo in itertools.combinations(range(len(cands)), q["zmax"]):
                cost = 0.0
                for n, c in notes.items():
                    d = min(abs(n - roots[i]) for i in combo)
                    cost += c * d ** 1.5
                if best is None or cost < best[0]:
                    best = (cost, combo)
            cands = [cands[i] for i in best[1]]
            for _, used in cands:
                used.clear()
            for n in notes:
                i = min(range(len(cands)), key=lambda i: abs(n - self.zone_root(cands[i][0])))
                cands[i][1].append(n)
        cands = [(z, sorted(used)) for z, used in cands if used]
        cands.sort(key=lambda zu: zu[1][0])
        plan = []
        for i, (z, used) in enumerate(cands):
            lo = 0 if i == 0 else (cands[i - 1][1][-1] + used[0]) // 2 + 1
            hi = 127 if i == len(cands) - 1 else (used[-1] + cands[i + 1][1][0]) // 2
            mean = int(round(sum(n * notes[n] for n in used) / sum(notes[n] for n in used)))
            plan.append((lo, hi, z, mean))
        return plan

    # -- conversion of one zone
    def zone_data(self, z, key, q, drum, drum_note=None):
        g = z["gens"]
        s = self.sf.samples[z["sample"]]
        root = g[58] if g[58] >= 0 else s["pitch"]
        tune = g[51] * 100 + g[52] + s["corr"]
        native = root - tune / 100.0
        if g[56] != 100:
            native = root - tune / 100.0
        looped = bool(g[54] & 1) and not drum
        rel = (z["sample"], g[0], g[1], g[2], g[3], g[4], g[12], g[45], g[50], looped, g[8], g[9], g[11],
               g[26], g[27], g[28], g[29], g[32] if g[11] else 0, round(native, 3) if looped else 0, drum,
               q["drum_rate"] if drum else q["rate"],
               (q["pre"], q["loop"]) if looped else oneshot_limit(g, key, q, drum, drum_note),
               key if g[11] else 0)
        if rel not in self.cache:
            pcm, r0, loop = self.sf.zone_pcm(z)
            y, rate, loop_start, natural = prepare_sample(pcm, r0, loop, native, g, key, q, drum, drum_note)
            peak = float(np.max(np.abs(y))) if len(y) else 0.0
            peak = peak or 1.0
            data = encode_adpcm(y / peak * 0.97, loop_start)
            self.cache[rel] = (data, dict(rate=rate, peak=peak / 0.97, looped=loop_start is not None,
                                          natural=natural))
            self.dirty = True
        return self.cache[rel]

    def bank_for(self, mus_data, spu_addr, budget, name=""):
        use = mus_usage(mus_data)
        for qi, q in enumerate(QUALITY_STEPS):
            entries, blobs, regions_by_prog, drum_zone = self.build(use, q)
            size = sum(len(b) for b in blobs)
            if size <= budget:
                break
        if size > budget:
            raise ValueError(f"{name}: music samples need {size} bytes, {budget} available")
        self.save_cache()
        self.reports.append(f"{name}: {len(entries)} zones, {len(blobs)} samples, {size // 1024} KB, "
                            f"quality step {qi} ({q['rate']} Hz)")
        # table
        offsets = []
        pos = 0
        for b in blobs:
            offsets.append(spu_addr + pos)
            pos += len(b)
        regions = []
        progstart = []
        for p in range(128):
            progstart.append(len(regions))
            regions += regions_by_prog.get(p, [])
        progstart.append(len(regions))
        table = bytearray(BANK_MAGIC + struct.pack("<HH", len(entries), len(regions)))
        table += struct.pack("<129H", *progstart)
        table += struct.pack("<H", 4096)                    # song gain, set below
        table += struct.pack("<128h", *drum_zone)
        for lo, hi, zi in regions:
            table += REGION_STRUCT.pack(lo, hi, zi)
        for e in entries:
            rec = ZONE_STRUCT.pack(offsets[e["blob"]], e["ref32"], e["gain"], e["adsr1"], e["adsr2"], e["pan"],
                                   e["flags"], e["excl"], e["rootkey"], e["scale"], 0)
            table += rec + bytes(ZONE_SIZE - len(rec))
        data = b"".join(blobs)
        gain_db, level, peak = self.song_gain(mus_data, bytes(table), data, spu_addr)
        struct.pack_into("<H", table, 8 + 258, int(round(4096 * 10.0 ** (gain_db / 20.0))))
        self.reports[-1] += f", level {level:.1f} dB peak {peak:.2f} -> {gain_db:+.1f} dB"
        return bytes(table), data

    def song_gain(self, mus_data, table, data, spu_addr):
        """Gain (dB) that brings a song towards the common loudness, from the preview model."""
        import hashlib
        key = ("gain", PREVIEW_VERSION, hashlib.sha1(mus_data + table + data).hexdigest(), TARGET_RMS_DB, MAX_PEAK)
        if key not in self.cache:
            mix = render_preview(mus_data, table, data, spu_addr, seconds=90.0, rate=11025)
            level, peak = loudness(mix)
            gain_db = max(-8.0, min(9.0, (TARGET_RMS_DB - level) * 0.7))
            if peak > 0:
                gain_db = min(gain_db, 20.0 * math.log10(MAX_PEAK / peak))
            self.cache[key] = (gain_db, level, peak)
            self.dirty = True
        return self.cache[key]

    def build(self, use, q):
        entries = []
        blobs = []
        blob_index = {}
        regions_by_prog = {}
        drum_zone = [-1] * 128

        def add_entry(z, key, drum, drum_note=None):
            data, meta = self.zone_data(z, key, q, drum, drum_note)
            if id(data) not in blob_index:
                blob_index[id(data)] = len(blobs)
                blobs.append(data)
            g = z["gens"]
            s = self.sf.samples[z["sample"]]
            root = g[58] if g[58] >= 0 else s["pitch"]
            tune = g[51] * 100 + g[52] + s["corr"]
            native = root - tune / 100.0
            ref32 = int(round(32.0 * native - 384.0 * math.log2(meta["rate"] / 44100.0)))
            atten_db = max(0.0, g[48] * EMU_ATTENUATION / 10.0)
            gain = meta["peak"] * 10.0 ** (-atten_db / 20.0)
            adsr1, adsr2 = make_adsr(g, key, meta["natural"], drum)
            pan = int(round(max(-500, min(500, g[17])) * 64 / 500.0))
            flags = ZF_DRUM if drum else 0
            scale = max(0, min(255, g[56]))
            if scale != 100:
                flags |= ZF_SCALED
            entries.append(dict(blob=blob_index[id(data)], ref32=ref32, gain=int(round(min(gain, 15.9) * 4096)),
                                adsr1=adsr1, adsr2=adsr2, pan=max(-64, min(63, pan)), flags=flags,
                                excl=max(0, min(255, g[57])), rootkey=max(0, min(127, root)), scale=scale))
            return len(entries) - 1

        for (kind, prog), counter in sorted(use.items()):
            if kind == "m":
                regs = []
                for lo, hi, z, mean in self.plan_program(prog, counter, q):
                    regs.append((lo, hi, add_entry(z, mean, False)))
                regions_by_prog[prog] = regs
            else:
                notes = defaultdict(Counter)
                for (n, v), c in counter.items():
                    notes[n][(n, v)] += c
                for n, cnt in sorted(notes.items()):
                    if drum_zone[n] >= 0:
                        continue
                    z = self.primary_zone(128, prog, n, median_velocity(cnt))
                    if z is not None:
                        drum_zone[n] = add_entry(z, n, True, n)
        return entries, blobs, regions_by_prog, drum_zone
