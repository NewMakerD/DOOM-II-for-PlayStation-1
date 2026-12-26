"""convert: DOOM2.WAD -> DOOM2.DAT, the data file on the doom2psx CD.

DOOM2.DAT starts with a table of contents; every entry is a "pack" (see src/psxdata.h):
  COMMON          loaded once at boot: tables, status bar/HUD graphics (VRAM), menu graphics,
                  weapon sprites, the palette, sounds every level needs (SPU)
  MAP01..MAP32    one level each: its textures and flats (VRAM), sprites, sounds (SPU), music,
                  render geometry and the id map lumps
  TITLE, INTER, FINALE, CAST   full screen pictures and their music
  DEMO1..DEMO3    the demos of the title loop

Everything a level needs is read in one go when it starts; nothing is streamed while playing.

Usage: python convert.py DOOM2.WAD OUTDIR [--zone-kb N] [--maps 1,2,...]
"""
import argparse
import hashlib
import math
import pickle
import struct
import sys
import time
from pathlib import Path

import numpy as np

import adpcm
import doomdata as dd
import geometry
import spritecodec
import vram

SECTOR = 2048
PK_RAM, PK_VRAM, PK_SPU, PK_TEMP, PK_MARKER = range(5)

SPU_BASE = 0x1010            # first byte after the 16-byte silent block at 0x1000
SPU_TOP = 0x80000
MUSIC_RESERVE = 100 * 1024   # instrument samples of the current song live at the top of SPU RAM
SOUNDFONT = Path(__file__).resolve().parent.parent / "soundfont" / "GeneralUser-GS.sf2"
NUMSFX = 109

DOOM2_MUSIC = ["runnin", "stalks", "countd", "betwee", "doom", "the_da", "shawn", "ddtblu", "in_cit", "dead",
               "stlks2", "theda2", "doom2", "ddtbl2", "runni2", "dead2", "stlks3", "romero", "shawn2", "messag",
               "count2", "ddtbl3", "ampie", "theda3", "adrian", "messg2", "romer2", "tense", "shawn3", "openin",
               "evil", "ultima"]

HUD_PERMANENT = (
    ["STARMS", "STTPRCNT", "STTMINUS", "STFB0"]
    + [f"STTNUM{i}" for i in range(10)]
    + [f"STYSNUM{i}" for i in range(10)]
    + [f"STGNUM{i}" for i in range(10)]
    + [f"STKEYS{i}" for i in range(6)]
    + [f"STFST{i}{j}" for i in range(5) for j in range(3)]
    + [f"STFTR{i}0" for i in range(5)] + [f"STFTL{i}0" for i in range(5)]
    + [f"STFOUCH{i}" for i in range(5)] + [f"STFEVL{i}" for i in range(5)] + [f"STFKILL{i}" for i in range(5)]
    + ["STFGOD0", "STFDEAD0"]
    + [f"STCFN{c:03d}" for c in range(33, 96)]
    + [f"AMMNUM{i}" for i in range(10)]
)

# menu graphics the Doom II menus use (drawn through the sprite cache)
MENU_PICS = ["M_DOOM", "M_NGAME", "M_OPTION", "M_LOADG", "M_SAVEG", "M_QUITG", "M_SKILL", "M_NEWG", "M_JKILL",
             "M_ROUGH", "M_HURT", "M_ULTRA", "M_NMARE", "M_SKULL1", "M_SKULL2", "M_OPTTTL", "M_ENDGAM", "M_MESSG",
             "M_MSGON", "M_MSGOFF", "M_SVOL", "M_SFXVOL", "M_MUSVOL", "M_THERML", "M_THERMM", "M_THERMR",
             "M_THERMO", "M_LSLEFT", "M_LSCNTR", "M_LSRGHT", "M_PAUSE", "M_MSENS"]

UIPIC_SIZE = 36
SLOT_BYTES = 64 * 256 * 2          # one VRAM slot
VRAM_RECORD_MAX = 12 * 1024        # larger sprite records stay in RAM (fetch buffer size on the console)
UF_RAM = 1                   # pixels live in main RAM (UIDATA) and are drawn through the sprite cache
TWO_PAGE_MAX_HALF = 10       # walls at half resolution a level may get for a second sprite cache page


def ensure_soundfont(path):
    """The SoundFont is kept in the repository in parts of 2 MB (slow networks cut long uploads);
    put it together when it is missing, checked against its SHA-256."""
    path = Path(path)
    hash_file = path.with_name(path.name + ".sha256")
    expected = hash_file.read_text().split()[0] if hash_file.exists() else None
    if path.exists() and (expected is None or hashlib.sha256(path.read_bytes()).hexdigest() == expected):
        return
    parts = sorted(path.parent.glob(path.name + ".part*"))
    if not parts:
        raise SystemExit(f"{path} is missing")
    data = b"".join(p.read_bytes() for p in parts)
    if expected and hashlib.sha256(data).hexdigest() != expected:
        raise SystemExit(f"{path}: the parts do not add up (an incomplete download?)")
    path.write_bytes(data)
    print(f"{path}: put together from {len(parts)} parts")


def rgb15(c, opaque_black=True):
    r, g, b = c
    v = (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10)
    if v == 0 and opaque_black:
        v = 0x8000
    return v


def align(n, a=4):
    return (n + a - 1) & ~(a - 1)


# ---------------------------------------------------------------------------- packs
class Pack:
    def __init__(self, name):
        self.name = name
        self.entries = []

    def add(self, name, kind, data, x=0, y=0, w=0, h=0, flags=0, order=None):
        self.entries.append({"name": name.upper()[:8], "kind": kind, "data": bytes(data), "x": x, "y": y, "w": w,
                             "h": h, "flags": flags, "order": len(self.entries) if order is None else order})

    def ram(self, name, data, order=None):
        self.add(name, PK_RAM, data, order=order)

    def temp(self, name, data, order=None):
        self.add(name, PK_TEMP, data, order=order)

    def marker(self, name):
        self.add(name, PK_MARKER, b"", order=-1)

    def vram(self, name, x, y, w, h, words):
        arr = np.asarray(words, dtype=np.uint16).reshape(h, w)
        self.add(name, PK_VRAM, arr.astype("<u2").tobytes(), x=x, y=y, w=w, h=h)

    def spu(self, name, addr, data):
        self.add(name, PK_SPU, data, x=addr & 0xFFFF, y=addr >> 16)

    def build(self):
        n = len(self.entries)
        header_size = align(16 + 32 * n, SECTOR)
        layout = sorted(range(n), key=lambda i: self.entries[i]["order"])
        offsets = [0] * n
        pos = header_size
        for i in layout:
            offsets[i] = pos
            pos += align(len(self.entries[i]["data"]), SECTOR)
        out = bytearray(pos)
        struct.pack_into("<4sIII", out, 0, b"DPSX", 1, n, header_size)
        for i, e in enumerate(self.entries):
            struct.pack_into("<8sIIHHhhhh", out, 16 + 32 * i, e["name"].encode("ascii"), offsets[i], len(e["data"]),
                             e["kind"], e["flags"], e["x"], e["y"], e["w"], e["h"])
            out[offsets[i]:offsets[i] + len(e["data"])] = e["data"]
        return bytes(out)

    def size_of_kind(self, kinds):
        return sum(len(e["data"]) for e in self.entries if e["kind"] in kinds)


# ---------------------------------------------------------------------------- converter
class Converter:
    def __init__(self, wad_path, src_dir, cache_dir, zone_kb, log=print):
        self.log = log
        self.wad = dd.Wad(wad_path)
        self.gfx = dd.Graphics(self.wad)
        self.info = dd.GameInfo(src_dir)
        self.palettes = dd.read_playpal(self.wad)
        self.pal = spritecodec.palette_array(self.palettes[0])
        self.zone_bytes = zone_kb * 1024
        self.cache_dir = Path(cache_dir)
        self.cache_dir.mkdir(parents=True, exist_ok=True)
        self.sound_cache = self._load_cache("sounds.pkl")
        self.quant_cache = self._load_cache("quant.pkl")
        self.sprite_lump_num = {n: i for i, n in enumerate(self.gfx.sprite_lump_names)}
        self._build_sprite_tables()
        self.common_ram_bytes = 0
        self.common_sfx_end = SPU_BASE
        self.reports = []
        import gmmusic
        ensure_soundfont(SOUNDFONT)
        self.music = gmmusic.GMConverter(SOUNDFONT, self.cache_dir)
        self.music_reserve = MUSIC_RESERVE

    # -- persistent caches (sound encoding and texture quantisation are slow in Python)
    def _load_cache(self, name):
        path = self.cache_dir / name
        if path.exists():
            try:
                return pickle.loads(path.read_bytes())
            except Exception:
                return {}
        return {}

    def save_caches(self):
        (self.cache_dir / "sounds.pkl").write_bytes(pickle.dumps(self.sound_cache))
        (self.cache_dir / "quant.pkl").write_bytes(pickle.dumps(self.quant_cache))

    # -- sprites: R_InitSpriteDefs
    def _build_sprite_tables(self):
        self.sprite_frames = []          # per sprite: list of (rotate, lumps[8], flipmask)
        names = self.gfx.sprite_lump_names
        for spr in self.info.sprnames:
            frames = {}
            for li, lname in enumerate(names):
                if not lname.startswith(spr) or len(lname) < 6:
                    continue
                for fch, rch, flip in ((lname[4], lname[5], False), (lname[6:7], lname[7:8], True)):
                    if not fch:
                        continue
                    frame = ord(fch) - ord("A")
                    rot = int(rch)
                    entry = frames.setdefault(frame, {"rotate": -1, "lumps": [-1] * 8, "flip": 0})
                    if rot == 0:
                        entry["rotate"] = 0
                        entry["lumps"] = [li] * 8
                        entry["flip"] = 0xFF if flip else 0
                    else:
                        entry["rotate"] = 1
                        entry["lumps"][rot - 1] = li
                        if flip:
                            entry["flip"] |= 1 << (rot - 1)
                        else:
                            entry["flip"] &= ~(1 << (rot - 1))
            maxframe = max(frames) if frames else -1
            self.sprite_frames.append([frames.get(f, {"rotate": 0, "lumps": [-1] * 8, "flip": 0})
                                       for f in range(maxframe + 1)])

    def lumps_for_types(self, types):
        frames_needed = set()
        for t in types:
            for s in self.info.type_states(t):
                st = self.info.states[self.info.state_num[s]]
                frames_needed.add((st["sprite"], st["frame"] & 0x7FFF))
        return self.lumps_for_frames(frames_needed)

    def lumps_for_frames(self, frames_needed):
        lumps = set()
        for spr, frame in frames_needed:
            si = self.info.sprite_num.get(spr)
            if si is None or frame >= len(self.sprite_frames[si]):
                continue
            for li in self.sprite_frames[si][frame]["lumps"]:
                if li >= 0:
                    lumps.add(li)
        return lumps

    def weapon_lumps(self):
        frames = set()
        for st in self.info.states:
            if st["sprite"] in dd.WEAPON_SPRITES:
                frames.add((st["sprite"], st["frame"] & 0x7FFF))
        return self.lumps_for_frames(frames)

    def sprite_frame(self, li):
        return spritecodec.Frame(li, self.gfx.sprite(li), self.pal)

    def sprite_frame_options(self, li):
        f = self.sprite_frame(li)
        key = ("spr2", li)
        if key in self.quant_cache:
            f.options = self.quant_cache[key]
        else:
            spritecodec.frame_options(f)
            self.quant_cache[key] = f.options
        return f

    def diagonal_substitutes(self, lumps, sprite_names):
        """Lumps that only show diagonal rotations (2, 4, 6, 8) of the given sprites, with the lump that can
        stand in for them (rotation 1 for 2/8, rotation 5 for 4/6)."""
        uses = {}
        for si, frames in enumerate(self.sprite_frames):
            spr = self.info.sprnames[si]
            for fi, fr in enumerate(frames):
                if fr["rotate"] != 1:
                    for li in set(fr["lumps"]):
                        uses.setdefault(li, []).append((spr, fi, 0, -1))
                    continue
                for rot in range(8):
                    li = fr["lumps"][rot]
                    sub = fr["lumps"][0] if rot in (1, 7) else (fr["lumps"][4] if rot in (3, 5) else -1)
                    uses.setdefault(li, []).append((spr, fi, rot, sub))
        result = {}
        for li in lumps:
            u = uses.get(li, [])
            if not u or any(spr not in sprite_names or sub < 0 for (spr, fi, rot, sub) in u):
                continue
            sub = u[0][3]
            if sub >= 0 and sub in lumps:
                result[li] = sub
        return result

    def encode_sprite_set(self, lumps, budget, label, allow_drop=False, rms_target=6.5, return_records=False):
        lumps = set(lumps)
        frames_all = {li: self.sprite_frame_options(li) for li in sorted(lumps)}
        opaque_all = {li: (int((f.idx != 0).sum()) if f.idx.size else 0) for li, f in frames_all.items()}

        def attempt(dropped_sprites):
            subst = self.diagonal_substitutes(lumps, dropped_sprites) if dropped_sprites else {}
            frames = [f for li, f in frames_all.items() if li not in subst]
            choice, total = spritecodec.optimize(frames, budget)
            opq = sum(opaque_all[f.key] for f in frames)
            err = sum(choice[f.key].error for f in frames)
            rms = math.sqrt(err / max(1, opq) / 3)
            return choice, total, rms, subst, frames

        choice, total, rms, subst, frames = attempt(set())
        dropped = []
        if allow_drop and rms > rms_target:
            rotated = {}
            for li in lumps:
                spr = self.gfx.sprite_lump_names[li][:4]
                rotated[spr] = rotated.get(spr, 0) + spritecodec.hull(frames_all[li].options)[0].size
            order = sorted((s for s in rotated if s not in ("PLAY",)), key=lambda s: -rotated[s])
            best = (rms, choice, total, subst, frames, [])
            for k in range(1, len(order) + 1):
                c2, t2, r2, s2, f2 = attempt(set(order[:k]))
                if r2 < best[0]:
                    best = (r2, c2, t2, s2, f2, order[:k])
                if r2 <= rms_target:
                    break
            rms, choice, total, subst, frames, dropped = best
        numlumps = len(self.gfx.sprite_lump_names)
        offsets = [-1] * numlumps
        blob = bytearray()
        hist = {}
        records = {}
        for f in frames:
            opt = choice[f.key]
            rec = spritecodec.encode(f, opt)
            records[f.key] = rec
            while len(blob) % 4:
                blob.append(0)
            offsets[f.key] = len(blob)
            blob += rec
            k = f"{opt.bits}{'h' if opt.half else ''}"
            hist[k] = hist.get(k, 0) + 1
        for li, sub in subst.items():
            offsets[li] = offsets[sub]
        self.log(f"  {label}: {len(frames)} lumps, {len(blob) // 1024} KB (budget {budget // 1024} KB), "
                 f"rms {rms:.1f}, {dict(sorted(hist.items()))}" + (f", 4 rotations: {dropped}" if dropped else ""))
        if return_records:
            return None, rms, records, subst
        data = (struct.pack("<IIII", numlumps, len(blob), 0, 0) + struct.pack(f"<{numlumps}i", *offsets)
                + bytes(blob))
        return data, rms

    # -- sounds
    def sfx_samples(self, name, rate):
        key = (name, rate)
        if key in self.sound_cache:
            return self.sound_cache[key]
        lump = "DS" + name.upper()
        if not self.wad.has(lump):
            self.sound_cache[key] = None
            return None
        src_rate, samples = adpcm.decode_dmx(self.wad.get(lump))
        samples = adpcm.trim_silence(samples)
        target = min(rate, src_rate)
        samples = adpcm.resample(samples, src_rate, target)
        data = adpcm.encode(samples)
        result = (data, target, len(samples))
        self.sound_cache[key] = result
        return result

    def sound_table(self, names, base_addr, rate_for):
        """Encode sounds; returns (table bytes, spu data, end address)."""
        table = [(0, 0, 0)] * NUMSFX
        data = bytearray()
        for name in sorted(names):
            sid = self.info.sfx_num.get(name)
            if sid is None:
                continue
            enc = self.sfx_samples(name, rate_for(name))
            if enc is None:
                continue
            blob, rate, nsamples = enc
            addr = base_addr + len(data)
            tics = max(1, (nsamples * 35 + rate - 1) // rate)
            table[sid] = (addr, adpcm.spu_pitch(rate), tics)
            data += blob
            while len(data) % 16:
                data.append(0)
        raw = b"".join(struct.pack("<IHH", a, p, t) for (a, p, t) in table)
        return raw, bytes(data), base_addr + len(data)

    # -- UI pictures
    def uipic_record(self, pic, flags, dataofs, parts):
        rec = struct.pack("<hhhhBBHI", pic.width, pic.height, pic.left, pic.top, flags, len(parts), 0, dataofs)
        for k in range(2):
            if k < len(parts):
                tpage, clut, u, v, x, w = parts[k]
                rec += struct.pack("<HHBBhh", tpage, clut, u, v, x, w)
            else:
                rec += bytes(10)
        assert len(rec) == UIPIC_SIZE
        return rec

    def place_pics_8bit(self, named_pics, regions, canvas):
        """Pack 8-bit pictures (split into <=256 texel wide parts) and draw them into the canvas."""
        items = []
        for name, pic in named_pics:
            x0 = 0
            k = 0
            while x0 < pic.width:
                w = min(252, pic.width - x0)
                it = vram.Item((name, k, x0, w), "pic8", w, pic.height)
                items.append(it)
                x0 += w
                k += 1
        ok, packer = vram.pack_items(items, regions)
        if not ok:
            raise RuntimeError("UI pictures do not fit in VRAM")
        parts = {}
        clut = vram.clut_id(*vram.MAIN_CLUT)
        for it in items:
            name, k, x0, w = it.key
            pic = dict(named_pics)[name]
            sub = bytearray()
            for y in range(pic.height):
                sub += pic.pixels[y * pic.width + x0:y * pic.width + x0 + w]
            words, w2 = vram.pack_texels8(sub, w, pic.height)
            canvas[it.y:it.y + pic.height, it.x:it.x + w2] = np.array(words, dtype=np.uint16).reshape(pic.height, w2)
            u, v = it.uv()
            parts.setdefault(name, []).append((k, (it.tpage(), clut, u, v, x0, w)))
        return {n: [p for _, p in sorted(v)] for n, v in parts.items()}, packer

    @staticmethod
    def canvas():
        return np.zeros((512, 1024), dtype=np.uint16)

    @staticmethod
    def emit_canvas(pack, canvas, regions, prefix):
        """Upload the used rows of each region."""
        n = 0
        for (x, y, w, h) in regions:
            block = canvas[y:y + h, x:x + w]
            rows = np.nonzero(block.any(axis=1))[0]
            if len(rows) == 0:
                continue
            y0, y1 = rows[0], rows[-1] + 1
            pack.vram(f"{prefix}{n:02d}", x, y + y0, w, y1 - y0, block[y0:y1].reshape(-1))
            n += 1

    # -------------------------------------------------------------------------------- COMMON
    def build_common(self):
        self.log("COMMON")
        pack = Pack("COMMON")
        pal0 = self.palettes[0]

        pack.ram("PLAYPAL", self.wad.get("PLAYPAL"))

        # global texture names and sizes (R_TextureNumForName, textureheight)
        data = struct.pack("<I", len(self.gfx.textures))
        for (name, w, h, patches) in self.gfx.textures:
            data += struct.pack("<8shhHH", name.encode("ascii"), w, h, 0, 0)
        pack.ram("TEXNAMES", data)
        data = struct.pack("<I", len(self.gfx.flat_names)) + b"".join(
            n.encode("ascii").ljust(8, b"\0") for n in self.gfx.flat_names)
        pack.ram("FLATNAME", data)

        # sprite definitions (R_InitSprites) and the size of every sprite lump
        frames_flat = []
        defs = []
        for frames in self.sprite_frames:
            defs.append((len(frames), len(frames_flat)))
            frames_flat += frames
        data = struct.pack("<III", len(defs), len(frames_flat), len(self.gfx.sprite_lump_names))
        data += b"".join(struct.pack("<HH", n, f) for n, f in defs)
        for fr in frames_flat:
            data += struct.pack("<8hBBH", *fr["lumps"], fr["flip"] & 0xFF, 1 if fr["rotate"] == 1 else 0, 0)
        for li in range(len(self.gfx.sprite_lump_names)):
            raw = self.wad.lump(self.gfx.sprite_lumps[li])
            if len(raw) >= 8:
                w, h, lo, to = struct.unpack_from("<hhhh", raw, 0)
            else:
                w = h = lo = to = 0
            data += struct.pack("<hhhh", w, h, lo, to)
        pack.ram("SPRINFO", data)

        # main CLUT (index 0 transparent, other blacks opaque)
        clut = [0] + [rgb15(pal0[i]) for i in range(1, 256)]
        pack.vram("CLUT", vram.MAIN_CLUT[0], vram.MAIN_CLUT[1], 256, 1, clut)

        # status bar in the strip below the framebuffers, other HUD graphics in the UI slot
        canvas = self.canvas()
        stbar = dd.decode_patch(self.wad.get("STBAR"))
        strip = [(vram.STBAR_POS[0], vram.STBAR_POS[1], 176, 32)]
        stbar_parts, _ = self.place_pics_8bit([("STBAR", stbar)], strip, canvas)
        ui_regions = [vram.slot_rect(c, r) for (c, r) in vram.UI_SLOTS]
        hud = [(n, dd.decode_patch(self.wad.get(n))) for n in HUD_PERMANENT if self.wad.has(n)]
        hud_parts, packer = self.place_pics_8bit(hud, ui_regions, canvas)
        self.ui_free = [r for r in packer.free if r[2] >= 16 and r[3] >= 16]
        self.log(f"  HUD graphics: {len(hud)} pictures, {packer.used * 100 // packer.total}% of the UI slots")
        self.emit_canvas(pack, canvas, strip + ui_regions, "UIV")

        # menu graphics stay in RAM (8-bit, lossless) and go through the sprite cache when drawn
        menu_names = [n for n in MENU_PICS if self.wad.has(n)]
        uidata = bytearray()
        records = []
        for name, pic in [("STBAR", stbar)] + hud:
            parts = stbar_parts[name] if name == "STBAR" else hud_parts[name]
            records.append((name, self.uipic_record(pic, 0, 0, parts)))
        for name in menu_names:
            pic = dd.decode_patch(self.wad.get(name))
            frame = spritecodec.Frame(name, pic, self.pal)
            opt = spritecodec.hull(spritecodec.frame_options(frame))[0]
            rec = spritecodec.encode(frame, opt)
            while len(uidata) % 4:
                uidata.append(0)
            records.append((name, self.uipic_record(pic, UF_RAM, len(uidata), [])))
            uidata += rec
        pack.ram("UIDIR", self.ui_directory(records))
        pack.ram("UIDATA", bytes(uidata) or b"\0\0\0\0")
        self.log(f"  menu graphics: {len(menu_names)} pictures, {len(uidata) // 1024} KB in RAM")

        # memory card icon: the status bar face, 16x16 in 16 colours (CLUT then 4-bit pixels)
        pack.ram("CARDICON", self.card_icon())

        # weapons (resident)
        weapon_data, _ = self.encode_sprite_set(self.weapon_lumps(), self.weapon_budget, "weapons")
        pack.ram("WEAPONS", weapon_data)

        # sounds every level uses
        names = set(dd.COMMON_SFX)
        table, data, end = self.sound_table(names, SPU_BASE, lambda n: 11025)
        pack.ram("SFXTAB", table)
        pack.spu("SFXDATA", SPU_BASE, data)
        self.common_sfx_end = align(end, 16)
        self.common_ram_bytes = pack.size_of_kind((PK_RAM,))
        self.log(f"  common sounds {len(data) // 1024} KB, RAM resident {self.common_ram_bytes // 1024} KB")
        return pack

    def card_icon(self):
        from PIL import Image
        pic = dd.decode_patch(self.wad.get("STFST01"))
        pal0 = np.array(self.palettes[0], np.uint8)
        px = np.frombuffer(bytes(pic.pixels), np.uint8).reshape(pic.height, pic.width)
        rgb = np.where((px != 0)[..., None], pal0[px], np.array((24, 0, 0), np.uint8)).astype(np.uint8)
        side = min(pic.width, pic.height - 2)
        crop = rgb[2:2 + side, (pic.width - side) // 2:(pic.width - side) // 2 + side]
        small = Image.fromarray(crop).resize((16, 16), Image.LANCZOS)
        quant = small.quantize(colors=16, method=Image.MEDIANCUT, dither=Image.NONE)
        qpal = (quant.getpalette() + [0] * 48)[:48]
        clut = [rgb15(tuple(qpal[3 * i:3 * i + 3])) for i in range(16)]
        idx = np.array(quant, np.uint8)
        packed = bytes(int(idx[y, x]) | (int(idx[y, x + 1]) << 4) for y in range(16) for x in range(0, 16, 2))
        return struct.pack("<16H", *clut) + packed

    @staticmethod
    def ui_directory(records):
        data = struct.pack("<I", len(records))
        for name, rec in records:
            data += name.encode("ascii")[:8].ljust(8, b"\0") + rec
        return data

    # -------------------------------------------------------------------------------- levels
    def needed_textures(self, md, sky_name):
        tex_num = self.gfx.texture_num
        sectors = md.sectors
        movable = set()
        line_tags = {}
        for (v1, v2, flags, special, tag, s0, s1) in md.linedefs:
            if special:
                line_tags.setdefault(tag, set()).add(special)
        for i, s in enumerate(sectors):
            if s[6] != 0 or s[5] in (10, 14):
                movable.add(i)
        manual_doors = {1, 26, 27, 28, 31, 32, 33, 34, 117, 118}
        donut = {9, 146, 155, 191}
        for (v1, v2, flags, special, tag, s0, s1) in md.linedefs:
            if s1 != -1 and special in manual_doors:
                movable.add(md.sidedefs[s1][5])
                movable.add(md.sidedefs[s0][5])
        if any(sp & donut for sp in line_tags.values()):
            movable = set(range(len(sectors)))
        used = set()
        for (v1, v2, flags, special, tag, s0, s1) in md.linedefs:
            for side, other in ((s0, s1), (s1, s0)):
                if side == -1:
                    continue
                xo, yo, top, bottom, mid, sec = md.sidedefs[side]
                if other == -1:
                    if mid != "-":
                        used.add(mid)
                    continue
                osec = md.sidedefs[other][5]
                fr, bk = sectors[sec], sectors[osec]
                both_move = sec in movable or osec in movable
                if top != "-" and (both_move or bk[1] < fr[1]):
                    used.add(top)
                if bottom != "-" and (both_move or bk[0] > fr[0]):
                    used.add(bottom)
                if mid != "-":
                    used.add(mid)
        result = set()
        for name in used:
            if name in tex_num:
                result.add(tex_num[name])
        # switch counterparts
        for a, b, ep in SWITCHES:
            for x, y in ((a, b), (b, a)):
                if x in tex_num and tex_num[x] in result and y in tex_num:
                    result.add(tex_num[y])
        # animation ranges (global order)
        for istex, last, first, speed in ANIMDEFS:
            if not istex or first not in tex_num or last not in tex_num:
                continue
            lo, hi = tex_num[first], tex_num[last]
            if any(lo <= t <= hi for t in result):
                result.update(range(lo, hi + 1))
        result.add(tex_num[sky_name])
        result.discard(0)
        return sorted(result)

    def needed_flats(self, md):
        flat_num = self.gfx.flat_num
        result = set()
        for s in md.sectors:
            for name in (s[2], s[3]):
                if name in flat_num and name != "F_SKY1":
                    result.add(flat_num[name])
        for istex, last, first, speed in ANIMDEFS:
            if istex or first not in flat_num or last not in flat_num:
                continue
            lo, hi = flat_num[first], flat_num[last]
            if any(lo <= f <= hi for f in result):
                result.update(range(lo, hi + 1))
        return sorted(result)

    def quantize16(self, key, pic, transparent):
        """16-colour CLUT for a texture/flat: returns (indices bytes, clut words, squared error)."""
        ck = ("q16", key)
        if ck in self.quant_cache:
            return self.quant_cache[ck]
        px = np.frombuffer(bytes(pic.pixels), dtype=np.uint8)
        opaque = px != 0
        vals, counts = np.unique(px[opaque], return_counts=True)
        ncol = 15 if transparent else 16
        colors = self.pal[vals]
        w = counts.astype(np.float64)
        if len(vals) <= ncol:
            cent = colors.copy()
        else:
            order = np.argsort(-w)
            cent = [colors[order[0]]]
            dmin = ((colors - cent[0]) ** 2).sum(axis=1)
            for _ in range(ncol - 1):
                j = int(np.argmax(dmin * w))
                if dmin[j] <= 0:
                    break
                cent.append(colors[j])
                dmin = np.minimum(dmin, ((colors - colors[j]) ** 2).sum(axis=1))
            cent = np.array(cent)
            for _ in range(20):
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
        cent = np.clip(np.round(cent), 0, 255)
        d = ((colors[:, None, :] - cent[None, :, :]) ** 2).sum(axis=2)
        assign = d.argmin(axis=1)
        err = float((d.min(axis=1) * w).sum())
        base = 1 if transparent else 0
        lut = np.zeros(256, dtype=np.uint8)
        lut[vals] = assign + base
        idx = np.where(opaque, lut[px], 0).astype(np.uint8)
        clut = [0] * 16
        for k, c in enumerate(cent):
            clut[k + base] = rgb15((int(c[0]), int(c[1]), int(c[2])))
        result = (bytes(idx), clut, err)
        self.quant_cache[ck] = result
        return result

    def build_level(self, mapnum):
        mapname = f"MAP{mapnum:02d}"
        self.log(mapname)
        md = dd.MapData(self.wad, mapname)
        pack = Pack(mapname)
        sky_name = "SKY1" if mapnum < 12 else ("SKY2" if mapnum < 21 else "SKY3")
        sky_index = self.gfx.texture_num[sky_name]

        # ---- render geometry
        polys = geometry.finish_polygons(geometry.subsector_polygons(md), unit=4)
        maxc = max(max(abs(x), abs(y)) for poly in polys for (x, y) in poly)
        shift = 2 if maxc * 4 < 32000 else (1 if maxc * 2 < 32000 else 0)
        unit = 1 << shift
        index = bytearray()
        verts = bytearray()
        nverts = 0
        for poly in polys:
            index += struct.pack("<HH", nverts, len(poly))
            for (x, y) in poly:
                verts += struct.pack("<hh", int(round(x * unit)), int(round(y * unit)))
                nverts += 1
        if nverts > 65535:
            raise RuntimeError("too many polygon vertices")
        pack.ram("SSPOLYS", struct.pack("<III", len(polys), nverts, shift) + bytes(index) + bytes(verts))
        lengths = geometry.seg_lengths(md)
        pack.ram("SEGLEN", struct.pack(f"<{len(lengths)}H", *lengths))

        # ---- music
        music_name = "D_" + DOOM2_MUSIC[mapnum - 1].upper()
        pack.ram(music_name, self.wad.get(music_name))
        self.add_music_bank(pack, music_name)

        # ---- sounds
        types = dd.map_types(self.info, md)
        closure = dd.type_closure(self.info, types | set(dd.ALWAYS_TYPES))
        sounds = set()
        for t in closure:
            sounds |= dd.type_sounds(self.info, t)
        sounds -= set(dd.COMMON_SFX)
        sfx_bytes, rate = self.add_level_sounds(pack, sounds, mapname)

        # ---- map lumps (directory order = id's ML_ order; file order = P_SetupLevel's read order)
        pack.marker(mapname)
        raw = md.raw
        sides = b"".join(struct.pack("<6h", xo, yo, self.tex_global(top), self.tex_global(bottom),
                                     self.tex_global(mid), sec)
                         for (xo, yo, top, bottom, mid, sec) in md.sidedefs)
        secs = b"".join(struct.pack("<7h", fh, ch, self.gfx.flat_num[fp], self.gfx.flat_num[cp], light, special, tag)
                        for (fh, ch, fp, cp, light, special, tag) in md.sectors)
        read_order = {"BLOCKMAP": 100, "VERTEXES": 101, "SECTORS": 102, "SIDEDEFS": 103, "LINEDEFS": 104,
                      "SSECTORS": 105, "NODES": 106, "SEGS": 107, "REJECT": 108, "THINGS": 109}
        for name in dd.ML_NAMES:
            if name == "SIDEDEFS":
                data = sides
            elif name == "SECTORS":
                data = secs
            else:
                data = raw[name]
            if name in ("REJECT", "BLOCKMAP"):
                pack.ram(name, data, order=read_order[name])
            else:
                pack.temp(name, data, order=read_order[name])

        # ---- how much memory the sprites can have
        tex_list = self.needed_textures(md, sky_name)
        flat_list = self.needed_flats(md)
        numtex = len(self.gfx.textures)
        numflat = len(self.gfx.flat_names)
        tables = 16 + 12 * (len(tex_list) + len(flat_list)) + 2 * (numtex + numflat) + 16
        resident = pack.size_of_kind((PK_RAM,)) + tables
        ram_budget = self.sprite_budget(md, resident)
        lumps = self.lumps_for_types(closure - {"MT_PLAYER"}) - self.weapon_lump_set
        lossless = sum(spritecodec.hull(self.sprite_frame_options(li).options)[0].size for li in lumps)
        good = int(lossless * 0.62)          # about 4-5 bits per texel: hard to tell from lossless
        storage_wanted = max(0, (good - ram_budget + SLOT_BYTES - 1) // SLOT_BYTES)

        # ---- textures and flats into VRAM (and spare slots for sprite data)
        alloc = self.allocate_vram(mapname, tex_list, flat_list, sky_index, storage_wanted)
        items, packer, regions, cache_pages, four_bit, half, storage = alloc
        if half:
            self.log(f"  half resolution textures: {[self.gfx.textures[t][0] for t in sorted(half)]}")
        records = self.draw_textures(pack, items, half)
        tmap = [-1] * numtex
        tex_blob = bytearray()
        for k, t in enumerate(tex_list):
            tmap[t] = k
            tex_blob += records[("tex", t)]
        pack.ram("TEXTURES", struct.pack("<II", len(tex_list), numtex) + bytes(tex_blob) +
                 struct.pack(f"<{numtex}h", *tmap))
        fmap = [-1] * numflat
        flat_blob = bytearray()
        for k, f in enumerate(flat_list):
            fmap[f] = k
            flat_blob += records[("flat", f)]
        pack.ram("FLATS", struct.pack("<II", len(flat_list), numflat) + bytes(flat_blob) +
                 struct.pack(f"<{numflat}h", *fmap))

        # ---- sprites: RAM first (most used frames), the rest in the spare VRAM slots
        sprite_data, rms, vram_kb = self.encode_level_sprites(pack, lumps, closure, ram_budget, storage)
        pack.ram("SPRITES", sprite_data, order=50)
        pack.ram("MAPINFO", struct.pack("<HH", len(cache_pages), sky_index) +
                 b"".join(struct.pack("<HH", c * 64, r * 256) for (c, r) in cache_pages) +
                 bytes(4 * (4 - len(cache_pages))), order=0)
        self.reports.append({"map": mapname, "textures": len(tex_list),
                             "tex4": sum(1 for k in four_bit if k[0] == "tex"), "half": len(half),
                             "flats": len(flat_list), "flat4": sum(1 for k in four_bit if k[0] == "flat"),
                             "vram_used": f"{packer.used * 100 // packer.total}%", "cache": len(cache_pages),
                             "storage_slots": len(storage), "sprite_kb": len(sprite_data) // 1024,
                             "sprite_vram_kb": vram_kb, "sprite_rms": round(rms, 1), "sfx_kb": sfx_bytes // 1024,
                             "sfx_rate": rate, "ram_kb": pack.size_of_kind((PK_RAM,)) // 1024})
        return pack

    def add_level_sounds(self, pack, sounds, mapname):
        budget = SPU_TOP - self.music_reserve - self.common_sfx_end
        rate = 11025
        while True:
            table, data, end = self.sound_table(sounds, self.common_sfx_end, lambda n, r=rate: r)
            if len(data) <= budget or rate <= 5513:
                break
            rate = {11025: 8000, 8000: 6000, 6000: 5513}[rate]
        if len(data) > budget:
            raise RuntimeError(f"{mapname}: sounds do not fit ({len(data)} > {budget})")
        pack.ram("SFXTAB", table)
        pack.spu("SFXDATA", self.common_sfx_end, data)
        return len(data), rate

    def add_music_bank(self, pack, music_name):
        """Instrument samples for a song (filled in by the music converter when available)."""
        if self.music is None:
            return
        table, data = self.music.bank_for(self.wad.get(music_name), SPU_TOP - self.music_reserve,
                                          self.music_reserve, music_name)
        pack.ram("B_" + music_name[2:], table)
        pack.spu("MUSDATA", SPU_TOP - self.music_reserve, data)

    def allocate_vram(self, mapname, tex_list, flat_list, sky_index, storage_wanted):
        tex_pics = self.level_tex_pics = {t: self.periodic(self.gfx.texture(t)) for t in tex_list}
        transparent = self.level_transparent = {t: any(v == 0 for v in tex_pics[t].pixels) for t in tex_list}
        candidates = []
        for t in tex_list:
            if t == sky_index:
                continue
            pic = tex_pics[t]
            _, _, err = self.quantize16(("tex", t), pic, transparent[t])
            saved = ((pic.width + 1) // 2 - (pic.width + 3) // 4) * pic.height
            candidates.append((err / max(1, saved), ("tex", t)))
        for f in flat_list:
            _, _, err = self.quantize16(("flat", f), self.gfx.flat(f), False)
            candidates.append((err / (16 * 64), ("flat", f)))
        candidates.sort()
        halves = sorted((t for t in tex_list if t != sky_index and tex_pics[t].width >= 16 and
                         tex_pics[t].height >= 16), key=lambda t: -tex_pics[t].width * tex_pics[t].height)
        self.level_sky_index = sky_index

        def make_items(four_bit, half):
            items = []
            for t in tex_list:
                pic = tex_pics[t]
                if t == sky_index:
                    kind = "sky8" if pic.width == 256 else "tex8"
                    items.append(vram.Item(("tex", t), kind, pic.width, pic.height))
                    continue
                kind = "tex4" if ("tex", t) in four_bit else "tex8"
                w, h = pic.width, pic.height
                if t in half:
                    w, h = (w + 1) // 2, (h + 1) // 2
                items.append(vram.Item(("tex", t), kind, w, h))
            for f in flat_list:
                items.append(vram.Item(("flat", f), "flat4" if ("flat", f) in four_bit else "flat8", 64, 64))
            return items

        def try_pack(items, regions):
            for key in (lambda it: (-it.height, -it.words, it.kind), lambda it: (-it.words * it.height, it.kind),
                        lambda it: (-it.words, -it.height, it.kind)):
                packer = vram.Packer(regions)
                ok = True
                for it in sorted(items, key=key):
                    if not packer.place(it):
                        ok = False
                        break
                if ok:
                    return packer
            return None

        storage_order = [(c, 0) for c in range(14, 4, -1)] + [(c, 1) for c in range(10, 4, -1)]
        for cache_pages in ([(11, 1), (13, 1)], [(11, 1)]):
            excluded = set(vram.UI_SLOTS)
            for (c, r) in cache_pages:
                excluded.add((c, r))
                excluded.add((c + 1, r))
            avail_storage = [s for s in storage_order if s not in excluded]
            if storage_wanted:
                # sprites need memory: all textures 4-bit, then as many spare slots as fit
                four_bit = set(k for _, k in candidates)
                for k in range(min(storage_wanted, len(avail_storage)), -1, -1):
                    storage = avail_storage[:k]
                    regions = vram.free_regions(excluded | set(storage)) + list(self.ui_free)
                    items = make_items(four_bit, set())
                    packer = try_pack(items, regions)
                    if packer:
                        return items, packer, regions, cache_pages, four_bit, set(), storage
            else:
                regions = vram.free_regions(excluded) + list(self.ui_free)
                total_free = sum(w * h for (_, _, w, h) in regions)
                four_bit = set()
                while True:
                    items = make_items(four_bit, set())
                    need = sum(it.words * it.height for it in items)
                    if need <= total_free:
                        packer = try_pack(items, regions)
                        if packer:
                            return items, packer, regions, cache_pages, four_bit, set(), []
                    if len(four_bit) >= len(candidates):
                        break
                    step = max(1, (len(candidates) - len(four_bit)) // 12)
                    for _, key in candidates[len(four_bit):len(four_bit) + step]:
                        four_bit.add(key)
            if len(cache_pages) == 2:
                # Two sprite cache pages matter more than a few sharp walls: with one page the sprites a
                # crowded level shows at once do not fit, and monsters vanish. All textures 4-bit, then the
                # fewest of the biggest ones at half resolution, then as many sprite storage slots as fit.
                four_bit = set(k for _, k in candidates)
                for nhalf in range(0, min(TWO_PAGE_MAX_HALF, len(halves)) + 1):
                    half = set(halves[:nhalf])
                    items = make_items(four_bit, half)
                    for k in range(min(storage_wanted, len(avail_storage)), -1, -1):
                        storage = avail_storage[:k]
                        regions = vram.free_regions(excluded | set(storage)) + list(self.ui_free)
                        packer = try_pack(items, regions)
                        if packer:
                            return items, packer, regions, cache_pages, four_bit, half, storage
        # last resort: one cache page, everything 4-bit, the biggest textures at half resolution
        cache_pages = [(11, 1)]
        excluded = set(vram.UI_SLOTS) | {(11, 1), (12, 1)}
        regions = vram.free_regions(excluded) + list(self.ui_free)
        four_bit = set(k for _, k in candidates)
        half = set()
        for t in [None] + halves:
            if t is not None:
                half.add(t)
            items = make_items(four_bit, half)
            packer = try_pack(items, regions)
            if packer:
                return items, packer, regions, cache_pages, four_bit, half, []
        raise RuntimeError(f"{mapname}: textures do not fit in VRAM")

    def draw_textures(self, pack, items, half):
        tex_pics = self.level_tex_pics
        transparent = self.level_transparent
        canvas = self.canvas()
        clut_canvas = {}
        next_clut = vram.COMMON_CLUT_SLOTS
        main_clut = vram.clut_id(*vram.MAIN_CLUT)
        records = {}
        regions_used = set()
        for it in items:
            kind, num = it.key
            pic = tex_pics[num] if kind == "tex" else self.gfx.flat(num)
            if kind == "tex" and num in half:
                pic = self.halve(pic)
            if it.mode == 1:
                words, w2 = vram.pack_texels8(pic.pixels, pic.width, pic.height)
                clut = main_clut
            else:
                qkey = it.key if not (kind == "tex" and num in half) else ("half",) + it.key
                idx, clut_words, _ = self.quantize16(qkey, pic, kind == "tex" and transparent[num])
                words, w2 = vram.pack_texels4(idx, pic.width, pic.height)
                cx, cy = vram.clut_slot_pos(next_clut)
                next_clut += 1
                if next_clut > 288:
                    raise RuntimeError("out of CLUT slots")
                clut_canvas[(cx, cy)] = clut_words
                clut = vram.clut_id(cx, cy)
            canvas[it.y:it.y + pic.height, it.x:it.x + w2] = np.array(words, dtype=np.uint16).reshape(pic.height, w2)
            u, v = it.uv()
            flags = (1 if it.mode == 0 else 0) | (2 if kind == "tex" and transparent[num] else 0)
            shift = 0
            if kind == "tex" and num in half:
                flags |= 4
                shift = 1
            full = tex_pics[num] if kind == "tex" else pic
            records[it.key] = struct.pack("<HHBBBBHH", it.tpage(), clut, u, v, flags, shift, full.width, full.height)
        # upload the used rows of every slot (slot sized rectangles keep the VRAM entries simple)
        for r in (0, 1):
            for c in vram.COLUMNS:
                x, y, w, h = vram.slot_rect(c, r)
                block = canvas[y:y + h, x:x + w]
                rows = np.nonzero(block.any(axis=1))[0]
                if len(rows):
                    y0, y1 = rows[0], rows[-1] + 1
                    pack.vram(f"TX{c:02d}{r}", x, y + y0, w, y1 - y0, block[y0:y1].reshape(-1))
        if clut_canvas:
            x0, y0, cw, ch = vram.CLUT_AREA
            for row in sorted(set(y for (_, y) in clut_canvas)):
                line = [0] * cw
                for (cx, cy), w16 in clut_canvas.items():
                    if cy == row:
                        line[cx - x0:cx - x0 + 16] = w16
                pack.vram(f"CL{row - y0:02d}", x0, row, cw, 1, line)
        return records

    def lump_priority(self, closure):
        """0: idle/walking frames (seen most), 1: attacks/pain/effects, 2: dying and dead."""
        prio = {}
        for mt in closure:
            info = self.info.mobjinfo[self.info.mobj_num[mt]]
            for field, p in (("spawnstate", 0), ("seestate", 0), ("painstate", 1), ("meleestate", 1),
                             ("missilestate", 1), ("deathstate", 2), ("xdeathstate", 2), ("raisestate", 2)):
                v = info[field]
                if not v.startswith("S_"):
                    continue
                for s in self.info.state_closure(v):
                    st = self.info.states[self.info.state_num[s]]
                    si = self.info.sprite_num.get(st["sprite"])
                    fr = st["frame"] & 0x7FFF
                    if si is None or fr >= len(self.sprite_frames[si]):
                        continue
                    for li in self.sprite_frames[si][fr]["lumps"]:
                        if li >= 0:
                            prio[li] = min(prio.get(li, 3), p)
        return prio

    def encode_level_sprites(self, pack, lumps, closure, ram_budget, storage):
        total_budget = ram_budget + len(storage) * (SLOT_BYTES - 1024)
        data_ram, rms, recs, subst = self.encode_sprite_set(lumps, total_budget, "sprites", allow_drop=True,
                                                            return_records=True)
        numlumps = len(self.gfx.sprite_lump_names)
        prio = self.lump_priority(closure)
        order = sorted(recs, key=lambda li: (prio.get(li, 1), -len(recs[li])))
        offsets = [-1] * numlumps
        blob = bytearray()
        vram_list = []
        slots = [(vram.slot_rect(c, r)[0], vram.slot_rect(c, r)[1]) for (c, r) in storage]
        slot_fill = [0] * len(slots)              # words used in each slot
        slot_data = [bytearray() for _ in slots]
        for li in order:
            rec = recs[li]
            in_ram = len(blob) + len(rec) <= ram_budget or not slots or len(rec) > VRAM_RECORD_MAX
            if not in_ram:
                words = (len(rec) + 1) // 2
                for s in range(len(slots)):
                    if slot_fill[s] + words <= 64 * 255:
                        break
                else:
                    s = -1
                if s < 0:
                    in_ram = True
            if in_ram:
                while len(blob) % 4:
                    blob.append(0)
                offsets[li] = len(blob)
                blob += rec
                continue
            start = slot_fill[s]
            x0, y0 = slots[s]
            vram_list.append((li, rec[:16], x0 + start % 64, y0 + start // 64, len(rec)))
            offsets[li] = -2 - (len(vram_list) - 1)
            slot_data[s] += rec
            if len(rec) & 1:
                slot_data[s].append(0)
            slot_fill[s] += (len(rec) + 1) // 2
        for li, sub in subst.items():
            offsets[li] = offsets[sub]
        vtable = b"".join(hdr + struct.pack("<HHI", vx, vy, size) for (li, hdr, vx, vy, size) in vram_list)
        data = (struct.pack("<IIII", numlumps, len(blob), len(vram_list), 0) + struct.pack(f"<{numlumps}i", *offsets)
                + bytes(blob) + vtable)
        for s, (x0, y0) in enumerate(slots):
            raw = bytes(slot_data[s])
            if not raw:
                continue
            if len(raw) % 128:
                raw += bytes(128 - len(raw) % 128)
            rows = len(raw) // 128
            words = np.frombuffer(raw, dtype="<u2")
            pack.vram(f"SV{s:02d}", x0, y0, 64, rows, words)
        vram_kb = sum(len(d) for d in slot_data) // 1024
        if vram_list:
            self.log(f"  sprite data in VRAM: {len(vram_list)} records, {vram_kb} KB in {len(slots)} slots")
        return data, rms, vram_kb

    @staticmethod
    def periodic(pic):
        """Smallest horizontal/vertical period of a texture (the renderer tiles it anyway)."""
        arr = np.frombuffer(bytes(pic.pixels), dtype=np.uint8).reshape(pic.height, pic.width)
        pw, ph = pic.width, pic.height
        for p in sorted(d for d in range(1, pic.width) if pic.width % d == 0):
            if np.array_equal(arr[:, :pic.width - p], arr[:, p:]):
                pw = p
                break
        for p in sorted(d for d in range(1, pic.height) if pic.height % d == 0):
            if np.array_equal(arr[:pic.height - p, :pw], arr[p:, :pw]):
                ph = p
                break
        if (pw, ph) == (pic.width, pic.height):
            return pic
        sub = arr[:ph, :pw]
        return dd.Pic(pw, ph, bytearray(sub.tobytes()))

    def halve(self, pic):
        arr = np.frombuffer(bytes(pic.pixels), dtype=np.uint8).reshape(pic.height, pic.width)
        small = spritecodec.half_resolution(arr, self.pal)
        return dd.Pic(small.shape[1], small.shape[0], bytearray(small.tobytes()))

    def tex_global(self, name):
        if name == "-" or not name:
            return 0
        return self.gfx.texture_num.get(name, 0)

    def sprite_budget(self, md, resident_bytes):
        lines = len(md.linedefs)
        sides = len(md.sidedefs)
        verts = len(md.vertexes)
        segs = len(md.segs)
        ss = len(md.ssectors)
        nodes = len(md.nodes)
        secs = len(md.sectors)
        bm = md.raw["BLOCKMAP"]
        bw, bh = struct.unpack_from("<hh", bm, 4)
        structs = (64 * lines + 20 * sides + 8 * verts + 32 * segs + 8 * ss + 52 * nodes + 92 * secs + 8 * lines
                   + 4 * bw * bh)
        things = sum(1 for t in md.things if not t[4] & 16)
        mobjs = (things + 120) * 184
        other = 48 * 1024
        margin = 40 * 1024
        free = self.zone_bytes - self.common_ram_bytes - resident_bytes - structs - mobjs - other - margin
        return max(64 * 1024, free)

    # -------------------------------------------------------------------------------- screens
    def build_screen_pack(self, name, pics, music, extra=None):
        self.log(name)
        pack = Pack(name)
        canvas = self.canvas()
        excluded = set(vram.UI_SLOTS)
        for (c, r) in vram.CACHE_PAGES_DEFAULT:
            excluded.add((c, r))
            excluded.add((c + 1, r))
        regions = vram.free_regions(excluded)
        named = [(n, p) for n, p in pics]
        parts, packer = self.place_pics_8bit(named, regions, canvas)
        self.emit_canvas(pack, canvas, regions, "SCV")
        records = [(n, self.uipic_record(p, 0, 0, parts[n])) for n, p in named]
        pack.ram("UIDIR", self.ui_directory(records))
        if music:
            pack.ram(music, self.wad.get(music))
            self.add_music_bank(pack, music)
        if extra:
            extra(pack)
        return pack

    def build_title(self):
        pics = [(n, dd.decode_patch(self.wad.get(n))) for n in ("TITLEPIC", "CREDIT")]
        return self.build_screen_pack("TITLE", pics, "D_DM2TTL")

    def build_inter(self):
        names = ["INTERPIC", "WIURH0", "WIURH1", "WISPLAT", "WIMINUS", "WIPCNT", "WIF", "WIENTER", "WIOSTK",
                 "WIOSTS", "WISCRT2", "WIOBJ", "WIOSTI", "WIFRGS", "WICOLON", "WITIME", "WISUCKS", "WIPAR",
                 "WIKILRS", "WIVCTMS", "WIMSTT"]
        names += [f"WINUM{i}" for i in range(10)]
        names += [f"CWILV{i:02d}" for i in range(32)]
        names += [f"STPB{i}" for i in range(4)] + [f"WIBP{i}" for i in range(1, 5)]
        pics = [(n, dd.decode_patch(self.wad.get(n))) for n in names if self.wad.has(n)]
        return self.build_screen_pack("INTER", pics, "D_DM2INT")

    def build_finale(self):
        names = ["SLIME16", "RROCK14", "RROCK07", "RROCK17", "RROCK13", "RROCK19"]
        pics = []
        for n in names:
            fl = self.gfx.flat(self.gfx.flat_num[n])
            pics.append((n, dd.Pic(64, 64, bytearray(fl.pixels))))
        return self.build_screen_pack("FINALE", pics, "D_READ_M")

    def build_cast(self):
        cast = ["MT_POSSESSED", "MT_SHOTGUY", "MT_CHAINGUY", "MT_TROOP", "MT_SERGEANT", "MT_SKULL", "MT_HEAD",
                "MT_KNIGHT", "MT_BRUISER", "MT_BABY", "MT_PAIN", "MT_UNDEAD", "MT_FATSO", "MT_VILE", "MT_SPIDER",
                "MT_CYBORG", "MT_PLAYER"]
        frames = set()
        for mt in cast:
            info = self.info.mobjinfo[self.info.mobj_num[mt]]
            for f in ("seestate", "meleestate", "missilestate", "deathstate"):
                v = info[f]
                if v.startswith("S_"):
                    for s in self.info.state_closure(v):
                        st = self.info.states[self.info.state_num[s]]
                        frames.add((st["sprite"], st["frame"] & 0x7FFF))
        # the cast shows rotation 0/1 only
        lumps = set()
        for spr, frame in frames:
            si = self.info.sprite_num[spr]
            if frame < len(self.sprite_frames[si]):
                li = self.sprite_frames[si][frame]["lumps"][0]
                if li >= 0:
                    lumps.add(li)
        sounds = set()
        for mt in cast:
            sounds |= dd.type_sounds(self.info, mt)
        sounds -= set(dd.COMMON_SFX)

        def extra(pack):
            data, _ = self.encode_sprite_set(lumps, 900 * 1024, "cast sprites")
            pack.ram("SPRITES", data)
            budget = SPU_TOP - MUSIC_RESERVE - self.common_sfx_end
            rate = 11025
            while True:
                table, sdata, end = self.sound_table(sounds, self.common_sfx_end, lambda n, r=rate: r)
                if len(sdata) <= budget or rate <= 5513:
                    break
                rate = {11025: 8000, 8000: 6000, 6000: 5513}[rate]
            pack.ram("SFXTAB", table)
            pack.spu("SFXDATA", self.common_sfx_end, sdata)

        pics = [("BOSSBACK", dd.decode_patch(self.wad.get("BOSSBACK")))]
        return self.build_screen_pack("CAST", pics, "D_EVIL", extra)

    # -------------------------------------------------------------------------------- all
    def build_all(self, out_path, maps, weapon_budget_kb=140):
        self.weapon_budget = weapon_budget_kb * 1024
        self.weapon_lump_set = self.weapon_lumps()
        packs = [self.build_common()]
        for m in maps:
            packs.append(self.build_level(m))
        packs.append(self.build_title())
        packs.append(self.build_inter())
        packs.append(self.build_finale())
        packs.append(self.build_cast())
        for i in (1, 2, 3):
            p = Pack(f"DEMO{i}")
            p.ram(f"DEMO{i}", self.wad.get(f"DEMO{i}"))
            packs.append(p)
        self.save_caches()
        self.music.save_cache()
        self.reports += self.music.reports
        blobs = [(p.name, p.build()) for p in packs]
        toc_size = align(8 + 24 * len(blobs), SECTOR)
        out = bytearray(toc_size)
        struct.pack_into("<4sI", out, 0, b"D2DT", len(blobs))
        pos = toc_size
        for i, (name, blob) in enumerate(blobs):
            struct.pack_into("<16sII", out, 8 + 24 * i, name.encode("ascii"), pos // SECTOR, len(blob))
            pos += len(blob)
        for name, blob in blobs:
            out += blob
        Path(out_path).write_bytes(bytes(out))
        self.log(f"{out_path}: {len(out) // 1024} KB, {len(blobs)} packs")
        return blobs


# id's animdefs (p_spec.c) and alphSwitchList (p_switch.c)
ANIMDEFS = [
    (False, "NUKAGE3", "NUKAGE1", 8), (False, "FWATER4", "FWATER1", 8), (False, "SWATER4", "SWATER1", 8),
    (False, "LAVA4", "LAVA1", 8), (False, "BLOOD3", "BLOOD1", 8), (False, "RROCK08", "RROCK05", 8),
    (False, "SLIME04", "SLIME01", 8), (False, "SLIME08", "SLIME05", 8), (False, "SLIME12", "SLIME09", 8),
    (True, "BLODGR4", "BLODGR1", 8), (True, "SLADRIP3", "SLADRIP1", 8), (True, "BLODRIP4", "BLODRIP1", 8),
    (True, "FIREWALL", "FIREWALA", 8), (True, "GSTFONT3", "GSTFONT1", 8), (True, "FIRELAVA", "FIRELAV3", 8),
    (True, "FIREMAG3", "FIREMAG1", 8), (True, "FIREBLU2", "FIREBLU1", 8), (True, "ROCKRED3", "ROCKRED1", 8),
    (True, "BFALL4", "BFALL1", 8), (True, "SFALL4", "SFALL1", 8), (True, "WFALL4", "WFALL1", 8),
    (True, "DBRAIN4", "DBRAIN1", 8),
]
SWITCHES = [
    ("SW1BRCOM", "SW2BRCOM", 1), ("SW1BRN1", "SW2BRN1", 1), ("SW1BRN2", "SW2BRN2", 1),
    ("SW1BRNGN", "SW2BRNGN", 1), ("SW1BROWN", "SW2BROWN", 1), ("SW1COMM", "SW2COMM", 1),
    ("SW1COMP", "SW2COMP", 1), ("SW1DIRT", "SW2DIRT", 1), ("SW1EXIT", "SW2EXIT", 1),
    ("SW1GRAY", "SW2GRAY", 1), ("SW1GRAY1", "SW2GRAY1", 1), ("SW1METAL", "SW2METAL", 1),
    ("SW1PIPE", "SW2PIPE", 1), ("SW1SLAD", "SW2SLAD", 1), ("SW1STARG", "SW2STARG", 1),
    ("SW1STON1", "SW2STON1", 1), ("SW1STON2", "SW2STON2", 1), ("SW1STONE", "SW2STONE", 1),
    ("SW1STRTN", "SW2STRTN", 1), ("SW1BLUE", "SW2BLUE", 2), ("SW1CMT", "SW2CMT", 2),
    ("SW1GARG", "SW2GARG", 2), ("SW1GSTON", "SW2GSTON", 2), ("SW1HOT", "SW2HOT", 2),
    ("SW1LION", "SW2LION", 2), ("SW1SATYR", "SW2SATYR", 2), ("SW1SKIN", "SW2SKIN", 2),
    ("SW1VINE", "SW2VINE", 2), ("SW1WOOD", "SW2WOOD", 2), ("SW1PANEL", "SW2PANEL", 3),
    ("SW1ROCK", "SW2ROCK", 3), ("SW1MET2", "SW2MET2", 3), ("SW1WDMET", "SW2WDMET", 3),
    ("SW1BRIK", "SW2BRIK", 3), ("SW1MOD1", "SW2MOD1", 3), ("SW1ZIM", "SW2ZIM", 3),
    ("SW1STON6", "SW2STON6", 3), ("SW1TEK", "SW2TEK", 3), ("SW1MARB", "SW2MARB", 3),
    ("SW1SKULL", "SW2SKULL", 3),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("wad")
    parser.add_argument("out")
    parser.add_argument("--src", default=str(Path(__file__).resolve().parent.parent / "src"))
    parser.add_argument("--cache", default=str(Path(__file__).resolve().parent.parent / "build" / "convcache"))
    parser.add_argument("--zone-kb", type=int, default=1000)
    parser.add_argument("--weapon-kb", type=int, default=140)
    parser.add_argument("--maps", default="1-32")
    args = parser.parse_args()
    maps = []
    for part in args.maps.split(","):
        if "-" in part:
            a, b = part.split("-")
            maps += list(range(int(a), int(b) + 1))
        else:
            maps.append(int(part))
    t0 = time.time()
    conv = Converter(args.wad, args.src, args.cache, args.zone_kb)
    conv.build_all(args.out, maps, args.weapon_kb)
    for r in conv.reports:
        print(r)
    print(f"done in {time.time() - t0:.0f} s")


if __name__ == "__main__":
    main()
