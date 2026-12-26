"""vram: PlayStation VRAM layout and a constrained MaxRects packer.

VRAM is 1024x512 16-bit words. Layout used by doom2psx:
  x 0..319,  y 0..479   two 320x240 framebuffers
  x 0..175,  y 480..511 status bar (STBAR, 8-bit)
  x 176..319, y 480..511 4-bit CLUTs (9 per row, 16 words each)
  x 320..575, y 511     the 8-bit main CLUT (PLAYPAL)
  x 320..1023           texture area: 11 columns of 64 words ("slots" of 64x256 words), 2 rows
Fixed slots: UI_SLOTS (permanent HUD graphics) and the sprite cache pages; everything else belongs to
the current level (or to full-screen pictures while no level is loaded).
"""

SLOT_W = 64
SLOT_H = 256
COLUMNS = list(range(5, 16))
UI_SLOTS = [(15, 0), (15, 1)]
CACHE_PAGES_DEFAULT = [(11, 1), (13, 1)]          # 8-bit pages, each two slots wide
MAIN_CLUT = (320, 511)
CLUT_AREA = (176, 480, 144, 32)                   # x, y, w, h (words): 9 CLUTs per row
STBAR_POS = (0, 480)
COMMON_CLUT_SLOTS = 40                            # CLUT slots 0..39 belong to COMMON


def clut_slot_pos(k):
    x0, y0, w, h = CLUT_AREA
    per_row = w // 16
    return x0 + (k % per_row) * 16, y0 + k // per_row


def clut_id(x, y):
    return (y << 6) | ((x >> 4) & 0x3F)


def tpage_id(x, y, mode):
    """mode 0 = 4-bit, 1 = 8-bit; x,y = page base in words."""
    return (mode << 7) | ((y & 0x100) >> 4) | ((x & 0x3FF) >> 6)


def slot_rect(c, r):
    x = c * SLOT_W
    y = r * SLOT_H
    h = SLOT_H
    if r == 1 and MAIN_CLUT[0] <= x < MAIN_CLUT[0] + 256:
        h = SLOT_H - 1
    return (x, y, SLOT_W, h)


def free_regions(excluded_slots):
    """Free rectangles: runs of adjacent slots in a row with the same usable height."""
    rects = []
    for r in (0, 1):
        run = None
        for c in COLUMNS:
            if (c, r) in excluded_slots:
                if run:
                    rects.append(run)
                    run = None
                continue
            x, y, w, h = slot_rect(c, r)
            if run and run[0] + run[2] == x and run[3] == h:
                run = (run[0], run[1], run[2] + w, h)
            else:
                if run:
                    rects.append(run)
                run = (x, y, w, h)
        if run:
            rects.append(run)
    return rects


class Item:
    """Something to place: kind is one of tex8, tex4, flat8, flat4, sky8, pic8, pic4."""

    def __init__(self, key, kind, width, height):
        self.key = key
        self.kind = kind
        self.width = width            # texels
        self.height = height
        # pictures and textures get two spare texels on the right when there is room in the page
        # (the GPU needs u0 + width <= 255; a 256 texel wide texture loses its last column instead)
        # (wall textures are tiled by the renderer, which clamps the last column at a page edge instead)
        pad = 2 if width + 2 <= 256 and kind.startswith("pic") else 0
        if kind in ("tex8", "pic8"):
            self.words = (width + pad + 1) // 2
        elif kind == "sky8":
            self.words = (width + 1) // 2
        elif kind in ("tex4", "pic4"):
            self.words = (width + pad + 3) // 4
        elif kind == "flat8":
            self.words = 32
        elif kind == "flat4":
            self.words = 16
        else:
            raise ValueError(kind)
        self.x = self.y = None

    @property
    def mode(self):
        return 0 if self.kind.endswith("4") else 1

    def valid_at(self, x, y):
        w, h = self.words, self.height
        if y // 256 != (y + h - 1) // 256:
            return False
        base = (x // 64) * 64
        span = 64 if self.mode == 0 else 128
        if x + w > base + span:
            return False
        if self.kind == "flat8":
            return (x - base) % 32 == 0 and (y % 256) % 64 == 0
        if self.kind == "flat4":
            return (x - base) % 16 == 0 and (y % 256) % 64 == 0
        if self.kind == "sky8":
            return x == base and (y % 256) + h <= 256
        return True

    def tpage(self):
        return tpage_id((self.x // 64) * 64, (self.y // 256) * 256, self.mode)

    def uv(self):
        base = (self.x // 64) * 64
        mult = 4 if self.mode == 0 else 2
        return (self.x - base) * mult, self.y % 256


class Packer:
    def __init__(self, regions):
        self.free = list(regions)
        self.total = sum(w * h for (_, _, w, h) in regions)
        self.used = 0

    def _candidates(self, item, rect):
        fx, fy, fw, fh = rect
        w, h = item.words, item.height
        if w > fw or h > fh:
            return
        xs = [fx]
        nxt = ((fx + 63) // 64) * 64
        if nxt != fx:
            xs.append(nxt)
        for align in (16, 32):
            a = ((fx + align - 1) // align) * align
            if a not in xs:
                xs.append(a)
        ys = [fy]
        for align in (64, 128, 256):
            a = ((fy + align - 1) // align) * align
            if a not in ys:
                ys.append(a)
        for x in sorted(xs):
            if x + w > fx + fw:
                continue
            for y in sorted(ys):
                if y + h > fy + fh:
                    continue
                if item.valid_at(x, y):
                    yield x, y
                    break

    def find(self, item):
        best = None
        for rect in self.free:
            for (x, y) in self._candidates(item, rect):
                fx, fy, fw, fh = rect
                short_side = min(fx + fw - x - item.words, fy + fh - y - item.height)
                long_side = max(fx + fw - x - item.words, fy + fh - y - item.height)
                score = (short_side, long_side, y, x)
                if best is None or score < best[0]:
                    best = (score, x, y)
        return best

    def place(self, item):
        found = self.find(item)
        if not found:
            return False
        _, x, y = found
        self._occupy(x, y, item.words, item.height)
        item.x, item.y = x, y
        self.used += item.words * item.height
        return True

    def _occupy(self, x, y, w, h):
        new_free = []
        for (fx, fy, fw, fh) in self.free:
            if x >= fx + fw or x + w <= fx or y >= fy + fh or y + h <= fy:
                new_free.append((fx, fy, fw, fh))
                continue
            if x > fx:
                new_free.append((fx, fy, x - fx, fh))
            if x + w < fx + fw:
                new_free.append((x + w, fy, fx + fw - x - w, fh))
            if y > fy:
                new_free.append((fx, fy, fw, y - fy))
            if y + h < fy + fh:
                new_free.append((fx, y + h, fw, fy + fh - y - h))
        pruned = []
        for i, a in enumerate(new_free):
            if a[2] <= 0 or a[3] <= 0:
                continue
            contained = False
            for j, b in enumerate(new_free):
                if i != j and b[0] <= a[0] and b[1] <= a[1] and a[0] + a[2] <= b[0] + b[2] and a[1] + a[3] <= b[1] + b[3]:
                    if a != b or i > j:
                        contained = True
                        break
            if not contained:
                pruned.append(a)
        self.free = pruned


def pack_items(items, regions):
    """Place all items (largest first). Returns True when everything fits."""
    packer = Packer(regions)
    order = sorted(items, key=lambda it: (-it.height, -it.words, it.kind))
    for item in order:
        if not packer.place(item):
            return False, packer
    return True, packer


class VramImage:
    """A 1024x512 word canvas used to collect upload rectangles."""

    def __init__(self):
        self.words = {}

    def put_rect(self, x, y, w, h, data_words):
        self.words[(x, y, w, h)] = data_words


def pack_texels8(pixels, width, height):
    """8-bit texels (row major) -> list of 16-bit words, width rounded up to even."""
    words = []
    w2 = (width + 1) // 2
    for y in range(height):
        row = pixels[y * width:(y + 1) * width]
        for k in range(w2):
            lo = row[2 * k]
            hi = row[2 * k + 1] if 2 * k + 1 < width else 0
            words.append(lo | (hi << 8))
    return words, w2


def pack_texels4(indices, width, height):
    words = []
    w4 = (width + 3) // 4
    for y in range(height):
        row = indices[y * width:(y + 1) * width]
        for k in range(w4):
            v = 0
            for j in range(4):
                xx = 4 * k + j
                if xx < width:
                    v |= (row[xx] & 15) << (4 * j)
            words.append(v)
    return words, w4
