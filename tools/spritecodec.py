"""spritecodec: compact sprite storage for main RAM, decoded into the 8-bit VRAM sprite cache.

Record layout (little endian, 4-byte aligned):
  u16 width, height      stored size (half of the original when flags bit 0 is set)
  u8  bits               bits per opaque texel (1..8)
  u8  flags              bit 0: stored at half resolution
  u16 runbytes           size of the transparency run stream
  s16 fullwidth, fullheight, leftoffset, topoffset   the picture as Doom positions it
  u8  table[1 << bits]   palette index per code (absent when bits == 8)
  u8  runs[runbytes]     per column: (skip, count) pairs, 0xFF ends the column
  pad to 4 bytes
  u32 texels[]           codes of the opaque texels, column by column, LSB first

The quality of every frame is chosen by an optimiser that spends a byte budget where it removes the
most visible error (palette-restricted k-means per frame, optionally half resolution).
"""
import heapq
import math
import struct

import numpy as np

TRANSPARENT_PENALTY = 3 * 160.0 ** 2


class Frame:
    """A sprite lump prepared for encoding."""

    def __init__(self, key, pic, pal):
        self.key = key
        self.width = pic.width
        self.height = pic.height
        self.left = pic.left
        self.top = pic.top
        self.idx = np.frombuffer(bytes(pic.pixels), dtype=np.uint8).reshape(pic.height, pic.width).copy() \
            if pic.width and pic.height else np.zeros((0, 0), dtype=np.uint8)
        self.pal = pal
        self.options = None


def palette_array(palette):
    return np.array(palette, dtype=np.float64)


def kmeans_palette(idx_values, weights, ncolors, pal, iterations=16):
    """Choose <= ncolors palette indices for the given used indices. Returns (mapping dict, sq error sum)."""
    colors = pal[idx_values]
    w = weights.astype(np.float64)
    order = np.argsort(-w)
    cent = [colors[order[0]]]
    dmin = ((colors - cent[0]) ** 2).sum(axis=1)
    for _ in range(ncolors - 1):
        j = int(np.argmax(dmin * w))
        if dmin[j] <= 0:
            break
        cent.append(colors[j])
        dmin = np.minimum(dmin, ((colors - colors[j]) ** 2).sum(axis=1))
    cent = np.array(cent)
    for _ in range(iterations):
        d = ((colors[:, None, :] - cent[None, :, :]) ** 2).sum(axis=2)
        assign = d.argmin(axis=1)
        new = cent.copy()
        for k in range(len(cent)):
            m = assign == k
            if m.any():
                new[k] = (colors[m] * w[m, None]).sum(axis=0) / w[m].sum()
        if np.allclose(new, cent, atol=0.05):
            cent = new
            break
        cent = new
    # snap to palette entries (index 0 is reserved for transparency)
    snapped = []
    for c in cent:
        dp = ((pal[1:] - c) ** 2).sum(axis=1)
        snapped.append(int(np.argmin(dp)) + 1)
    snapped = sorted(set(snapped))
    sc = pal[snapped]
    d = ((colors[:, None, :] - sc[None, :, :]) ** 2).sum(axis=2)
    choice = d.argmin(axis=1)
    mapping = {int(idx_values[i]): snapped[int(choice[i])] for i in range(len(idx_values))}
    err = float((d.min(axis=1) * w).sum())
    return mapping, err


def half_resolution(idx, pal):
    """2x2 box reduction: opaque when at least two of four texels are; colour = palette-snapped mean."""
    h, w = idx.shape
    h2, w2 = (h + 1) // 2, (w + 1) // 2
    pad = np.zeros((h2 * 2, w2 * 2), dtype=np.uint8)
    pad[:h, :w] = idx
    blocks = pad.reshape(h2, 2, w2, 2).transpose(0, 2, 1, 3).reshape(h2, w2, 4)
    opaque = (blocks != 0)
    count = opaque.sum(axis=2)
    rgb = pal[blocks]                                   # h2,w2,4,3
    summ = (rgb * opaque[..., None]).sum(axis=2)
    mean = summ / np.maximum(count, 1)[..., None]
    flat = mean.reshape(-1, 3)
    out = np.zeros(h2 * w2, dtype=np.uint8)
    keep = (count.reshape(-1) >= 2)
    if keep.any():
        sel = flat[keep]
        # nearest palette colour, in chunks to bound memory
        res = []
        for s in range(0, len(sel), 4096):
            part = sel[s:s + 4096]
            dp = ((part[:, None, :] - pal[None, 1:, :]) ** 2).sum(axis=2)
            res.append(np.argmin(dp, axis=1) + 1)
        out[keep] = np.concatenate(res).astype(np.uint8)
    return out.reshape(h2, w2)


def upsample(idx_half, shape):
    up = np.repeat(np.repeat(idx_half, 2, axis=0), 2, axis=1)
    return up[:shape[0], :shape[1]]


def squared_error(orig, approx, pal):
    a_op = orig != 0
    b_op = approx != 0
    both = a_op & b_op
    err = 0.0
    if both.any():
        err += float(((pal[orig[both]] - pal[approx[both]]) ** 2).sum())
    err += float((a_op != b_op).sum()) * TRANSPARENT_PENALTY
    return err


def run_stream(idx):
    """Transparency runs, column major. Returns bytes."""
    h, w = idx.shape
    out = bytearray()
    for x in range(w):
        col = idx[:, x] != 0
        y = 0
        while y < h:
            start = y
            while y < h and not col[y]:
                y += 1
            if y >= h:
                break
            skip = y - start
            while skip > 254:
                out += bytes((254, 0))
                skip -= 254
            run_start = y
            while y < h and col[y]:
                y += 1
            length = y - run_start
            while length > 255:
                out += bytes((skip, 255))
                skip = 0
                length -= 255
            out += bytes((skip, length))
        out.append(0xFF)
    return bytes(out)


HEADER = 16


def encoded_size(opaque_count, runbytes, bits):
    table = (1 << bits) if bits < 8 else 0
    head = HEADER + table + runbytes
    head = (head + 3) & ~3
    words = (opaque_count * bits + 31) // 32
    return head + 4 * words


class Option:
    __slots__ = ("bits", "half", "mapping", "size", "error", "idx")

    def __init__(self, bits, half, mapping, size, error, idx):
        self.bits = bits
        self.half = half
        self.mapping = mapping          # dict palette index -> palette index (None = identity)
        self.size = size
        self.error = error
        self.idx = idx                  # stored index image (after half-res), before mapping


def frame_options(frame, allow_half=True, min_bits=3):
    """Candidate encodings of a frame, cheapest error first. Cached on the frame."""
    if frame.options is not None:
        return frame.options
    pal = frame.pal
    idx = frame.idx
    opts = []
    if idx.size == 0:
        frame.options = [Option(8, False, None, 8, 0.0, idx)]
        return frame.options
    variants = [(False, idx)]
    if allow_half and idx.shape[0] >= 24 and idx.shape[1] >= 24:
        variants.append((True, half_resolution(idx, pal)))
    for half, img in variants:
        runs = run_stream(img)
        vals = img[img != 0]
        n_op = len(vals)
        if n_op == 0:
            opts.append(Option(1, half, {}, encoded_size(0, len(runs), 1), 0.0, img))
            continue
        used, counts = np.unique(vals, return_counts=True)
        lossless_bits = max(1, math.ceil(math.log2(len(used)))) if len(used) > 1 else 1
        base_err = squared_error(idx, upsample(img, idx.shape), pal) if half else 0.0
        top = min(8, lossless_bits)
        if top == 8 and len(used) > 128:
            opts.append(Option(8, half, None, encoded_size(n_op, len(runs), 8), base_err, img))
        else:
            mapping = {int(u): int(u) for u in used}
            opts.append(Option(top, half, mapping, encoded_size(n_op, len(runs), top), base_err, img))
        for bits in range(min(top, 8) - 1, min_bits - 1, -1):
            mapping, err = kmeans_palette(used, counts, 1 << bits, pal)
            if half:
                mapped = img.copy()
                lut = np.zeros(256, dtype=np.uint8)
                for a, b in mapping.items():
                    lut[a] = b
                mapped = lut[img]
                err = squared_error(idx, upsample(mapped, idx.shape), pal)
            opts.append(Option(bits, half, mapping, encoded_size(n_op, len(runs), bits), err, img))
    frame.options = opts
    return opts


def hull(options):
    """Lower convex hull of (size, error), from the biggest size down."""
    pts = sorted(options, key=lambda o: (-o.size, o.error))
    out = []
    for o in pts:
        if out and o.error >= out[-1].error and o.size >= out[-1].size:
            continue
        if out and o.size == out[-1].size:
            if o.error < out[-1].error:
                out[-1] = o
            continue
        out.append(o)
        # keep convexity: slope (error increase per byte saved) must increase along the hull
        while len(out) >= 3:
            a, b, c = out[-3], out[-2], out[-1]
            s1 = (b.error - a.error) / max(1, a.size - b.size)
            s2 = (c.error - b.error) / max(1, b.size - c.size)
            if s2 < s1:
                out.pop(-2)
            else:
                break
    # drop points whose error is not increasing (dominated)
    clean = [out[0]]
    for o in out[1:]:
        if o.size < clean[-1].size:
            clean.append(o)
    return clean


def optimize(frames, budget, weights=None):
    """Pick one option per frame so that the total size fits the budget with minimal weighted error.

    Returns (choices dict key -> Option, total size)."""
    hulls = {}
    choice = {}
    total = 0
    for f in frames:
        h = hull(frame_options(f))
        hulls[f.key] = h
        choice[f.key] = 0
        total += h[0].size
    heap = []

    def push(key):
        h = hulls[key]
        i = choice[key]
        if i + 1 < len(h):
            w = (weights or {}).get(key, 1.0)
            slope = (h[i + 1].error - h[i].error) * w / max(1, h[i].size - h[i + 1].size)
            heapq.heappush(heap, (slope, key, i))

    for key in hulls:
        push(key)
    while total > budget and heap:
        slope, key, i = heapq.heappop(heap)
        if choice[key] != i:
            continue
        h = hulls[key]
        total -= h[i].size - h[i + 1].size
        choice[key] = i + 1
        push(key)
    return {k: hulls[k][choice[k]] for k in hulls}, total


def encode(frame, opt):
    img = opt.idx
    h, w = img.shape if img.size else (0, 0)
    bits = opt.bits
    runs = run_stream(img) if img.size else b""
    flags = 1 if opt.half else 0
    out = bytearray(struct.pack("<HHBBHhhhh", w, h, bits, flags, len(runs), frame.width, frame.height, frame.left,
                                frame.top))
    code_of = None
    if bits < 8:
        table = sorted(set(opt.mapping.values())) if opt.mapping else []
        if len(table) > (1 << bits):
            raise ValueError("table too large")
        table_bytes = bytearray(1 << bits)
        for i, v in enumerate(table):
            table_bytes[i] = v
        out += table_bytes
        code_of = {v: i for i, v in enumerate(table)}
    out += runs
    while len(out) % 4:
        out.append(0)
    acc = 0
    nacc = 0
    words = bytearray()
    if img.size:
        cols = img.T
        for x in range(w):
            col = cols[x]
            for v in col[col != 0]:
                v = int(v)
                if bits < 8:
                    v = code_of[opt.mapping[v]]
                acc |= v << nacc
                nacc += bits
                while nacc >= 32:
                    words += struct.pack("<I", acc & 0xFFFFFFFF)
                    acc >>= 32
                    nacc -= 32
    if nacc:
        words += struct.pack("<I", acc & 0xFFFFFFFF)
    out += words
    return bytes(out)


def decode(record):
    """Reference decoder (mirrors the C code) for tests: returns an index image."""
    w, h, bits, flags, runbytes = struct.unpack_from("<HHBBH", record, 0)
    pos = HEADER
    table = None
    if bits < 8:
        table = record[pos:pos + (1 << bits)]
        pos += 1 << bits
    runs = record[pos:pos + runbytes]
    pos += runbytes
    pos = (pos + 3) & ~3
    out = np.zeros((h, w), dtype=np.uint8)
    bitpos = pos * 8
    data = record
    r = 0
    mask = (1 << bits) - 1
    for x in range(w):
        y = 0
        while True:
            skip = runs[r]
            r += 1
            if skip == 0xFF:
                break
            count = runs[r]
            r += 1
            y += skip
            for _ in range(count):
                byte = bitpos >> 3
                chunk = int.from_bytes(data[byte:byte + 3].ljust(3, b"\0"), "little")
                v = (chunk >> (bitpos & 7)) & mask
                bitpos += bits
                out[y, x] = table[v] if table is not None else v
                y += 1
    return out
