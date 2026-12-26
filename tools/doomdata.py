"""doomdata: WAD access and the game tables of id's info.c / sounds.c (used by the converter).

Only the IWAD is read; nothing here writes files.
"""
import re
import struct
from pathlib import Path

TRANSPARENT = 0
BLACK_SUBSTITUTE = 247          # palette index 247 is pure black too; index 0 means "transparent" on the GPU


# ---------------------------------------------------------------------------- WAD
class Wad:
    def __init__(self, path):
        self.data = Path(path).read_bytes()
        ident, count, offset = struct.unpack_from("<4sII", self.data, 0)
        if ident not in (b"IWAD", b"PWAD"):
            raise ValueError("not a WAD file")
        self.lumps = []
        for i in range(count):
            pos, size, raw = struct.unpack_from("<II8s", self.data, offset + 16 * i)
            name = raw.split(b"\0")[0].decode("ascii", "replace").upper()
            self.lumps.append((name, pos, size))
        self.index = {}
        for i, (name, _, _) in enumerate(self.lumps):
            self.index[name] = i          # last occurrence wins, like W_GetNumForName

    def lump(self, index):
        _, pos, size = self.lumps[index]
        return self.data[pos:pos + size]

    def find(self, name):
        return self.index[name.upper()]

    def has(self, name):
        return name.upper() in self.index

    def get(self, name):
        return self.lump(self.find(name))

    def range_between(self, start_marker, end_marker):
        """Lump indices strictly between two markers (all lumps, like id's firstflat..lastflat)."""
        first = self.find(start_marker) + 1
        last = self.find(end_marker)
        return list(range(first, last))


class Pic:
    def __init__(self, width, height, pixels, left=0, top=0):
        self.width = width
        self.height = height
        self.pixels = pixels            # bytearray, row major, 0 = transparent
        self.left = left
        self.top = top

    def opaque_count(self):
        return sum(1 for v in self.pixels if v)


def decode_patch(data):
    width, height, left, top = struct.unpack_from("<hhhh", data, 0)
    pixels = bytearray(width * height)
    for x in range(width):
        pos = struct.unpack_from("<I", data, 8 + 4 * x)[0]
        while data[pos] != 0xFF:
            topdelta = data[pos]
            length = data[pos + 1]
            src = pos + 3
            for k in range(length):
                y = topdelta + k
                if 0 <= y < height:
                    value = data[src + k]
                    pixels[y * width + x] = value if value != TRANSPARENT else BLACK_SUBSTITUTE
            pos += length + 4
    return Pic(width, height, pixels, left, top)


def read_playpal(wad):
    data = wad.get("PLAYPAL")
    palettes = []
    for p in range(len(data) // 768):
        palettes.append([tuple(data[p * 768 + 3 * i:p * 768 + 3 * i + 3]) for i in range(256)])
    return palettes


def read_textures(wad):
    """Global texture list in TEXTURE1/TEXTURE2 order: [(name, width, height, patches)]."""
    pnames_data = wad.get("PNAMES")
    count = struct.unpack_from("<I", pnames_data, 0)[0]
    pnames = [pnames_data[4 + 8 * i:12 + 8 * i].split(b"\0")[0].decode().upper() for i in range(count)]
    textures = []
    for lump_name in ("TEXTURE1", "TEXTURE2"):
        if not wad.has(lump_name):
            continue
        data = wad.get(lump_name)
        num = struct.unpack_from("<I", data, 0)[0]
        offsets = struct.unpack_from(f"<{num}I", data, 4)
        for off in offsets:
            name = data[off:off + 8].split(b"\0")[0].decode().upper()
            _, width, height, _, patch_count = struct.unpack_from("<IhhIh", data, off + 8)
            patches = []
            for p in range(patch_count):
                ox, oy, pidx, _, _ = struct.unpack_from("<hhhhh", data, off + 22 + 10 * p)
                patches.append((ox, oy, pnames[pidx]))
            textures.append((name, width, height, patches))
    return textures


class Graphics:
    """Caches of decoded pictures (patches, composed textures, flats, sprites)."""

    def __init__(self, wad):
        self.wad = wad
        self.textures = read_textures(wad)
        self.texture_num = {}
        for i, t in enumerate(self.textures):
            self.texture_num.setdefault(t[0], i)
        self.flat_lumps = wad.range_between("F_START", "F_END")
        self.flat_names = [wad.lumps[i][0] for i in self.flat_lumps]
        self.flat_num = {}
        for i, n in enumerate(self.flat_names):
            self.flat_num[n] = i                  # R_FlatNumForName: last match in the range
        self.sprite_lumps = wad.range_between("S_START", "S_END")
        self.sprite_lump_names = [wad.lumps[i][0] for i in self.sprite_lumps]
        self.patch_lump = {}
        for name, _, _ in wad.lumps:
            pass
        self._patch_cache = {}
        self._tex_cache = {}
        self._flat_cache = {}
        self._sprite_cache = {}

    def patch(self, name):
        key = name.upper()
        if key not in self._patch_cache:
            self._patch_cache[key] = decode_patch(self.wad.get(key))
        return self._patch_cache[key]

    def texture(self, index):
        if index not in self._tex_cache:
            name, width, height, patches = self.textures[index]
            pixels = bytearray(width * height)
            for ox, oy, pname in patches:
                patch = self.patch(pname)
                for py in range(patch.height):
                    y = oy + py
                    if not 0 <= y < height:
                        continue
                    row = py * patch.width
                    for px in range(patch.width):
                        x = ox + px
                        if 0 <= x < width:
                            value = patch.pixels[row + px]
                            if value:
                                pixels[y * width + x] = value
            self._tex_cache[index] = Pic(width, height, pixels)
        return self._tex_cache[index]

    def flat(self, index):
        if index not in self._flat_cache:
            raw = self.wad.lump(self.flat_lumps[index])[:4096]
            if len(raw) < 4096:
                raw = raw + bytes(4096 - len(raw))
            self._flat_cache[index] = Pic(64, 64, bytearray(v if v else BLACK_SUBSTITUTE for v in raw))
        return self._flat_cache[index]

    def sprite(self, index):
        if index not in self._sprite_cache:
            data = self.wad.lump(self.sprite_lumps[index])
            if len(data) < 8:
                self._sprite_cache[index] = Pic(0, 0, bytearray())
            else:
                self._sprite_cache[index] = decode_patch(data)
        return self._sprite_cache[index]


# ---------------------------------------------------------------------------- maps
ML_NAMES = ["THINGS", "LINEDEFS", "SIDEDEFS", "VERTEXES", "SEGS", "SSECTORS", "NODES", "SECTORS", "REJECT", "BLOCKMAP"]


class MapData:
    def __init__(self, wad, mapname):
        self.name = mapname
        start = wad.find(mapname)
        self.raw = {}
        for k, name in enumerate(ML_NAMES):
            lname = wad.lumps[start + 1 + k][0]
            if lname != name:
                raise ValueError(f"{mapname}: expected {name}, found {lname}")
            self.raw[name] = wad.lump(start + 1 + k)
        r = self.raw
        self.things = [struct.unpack_from("<5h", r["THINGS"], 10 * i) for i in range(len(r["THINGS"]) // 10)]
        self.linedefs = [struct.unpack_from("<7h", r["LINEDEFS"], 14 * i) for i in range(len(r["LINEDEFS"]) // 14)]
        self.sidedefs = []
        for i in range(len(r["SIDEDEFS"]) // 30):
            xo, yo = struct.unpack_from("<hh", r["SIDEDEFS"], 30 * i)
            names = [r["SIDEDEFS"][30 * i + 4 + 8 * k:30 * i + 12 + 8 * k].split(b"\0")[0].decode().upper() for k in range(3)]
            sector = struct.unpack_from("<h", r["SIDEDEFS"], 30 * i + 28)[0]
            self.sidedefs.append((xo, yo, names[0], names[1], names[2], sector))
        self.vertexes = [struct.unpack_from("<hh", r["VERTEXES"], 4 * i) for i in range(len(r["VERTEXES"]) // 4)]
        self.segs = [struct.unpack_from("<6h", r["SEGS"], 12 * i) for i in range(len(r["SEGS"]) // 12)]
        self.ssectors = [struct.unpack_from("<2h", r["SSECTORS"], 4 * i) for i in range(len(r["SSECTORS"]) // 4)]
        self.nodes = [struct.unpack_from("<4h8h2H", r["NODES"], 28 * i) for i in range(len(r["NODES"]) // 28)]
        self.sectors = []
        for i in range(len(r["SECTORS"]) // 26):
            fh, ch = struct.unpack_from("<hh", r["SECTORS"], 26 * i)
            fp = r["SECTORS"][26 * i + 4:26 * i + 12].split(b"\0")[0].decode().upper()
            cp = r["SECTORS"][26 * i + 12:26 * i + 20].split(b"\0")[0].decode().upper()
            light, special, tag = struct.unpack_from("<3h", r["SECTORS"], 26 * i + 20)
            self.sectors.append((fh, ch, fp, cp, light, special, tag))

    def seg_sector(self, seg_index):
        v1, v2, angle, linedef, side, offset = self.segs[seg_index]
        line = self.linedefs[linedef]
        return self.sidedefs[line[5 + side]][5]

    def subsector_sector(self, ss):
        count, first = self.ssectors[ss]
        return self.seg_sector(first)


# ---------------------------------------------------------------------------- id tables (info.c, sounds.c)
class GameInfo:
    def __init__(self, src_dir):
        src_dir = Path(src_dir)
        info_c = (src_dir / "info.c").read_text(errors="replace")
        sounds_c = (src_dir / "sounds.c").read_text(errors="replace")
        block = info_c[info_c.index("char *sprnames"):]
        block = block[:block.index("};")]
        self.sprnames = re.findall(r'"(\w{4})"', block)
        self.sprite_num = {n: i for i, n in enumerate(self.sprnames)}

        self.states = []
        self.state_num = {}
        pattern = re.compile(r"\{SPR_(\w+),(\d+),(-?\d+),\{(\w+)\},(\w+),(-?\d+),(-?\d+)\},?\s*//\s*(\w+)")
        for m in pattern.finditer(info_c):
            sprite, frame, tics, action, nextstate, misc1, misc2, name = m.groups()
            self.state_num[name] = len(self.states)
            self.states.append({
                "name": name, "sprite": sprite, "frame": int(frame), "tics": int(tics),
                "action": None if action == "NULL" else action, "next": nextstate,
            })

        fields = ["doomednum", "spawnstate", "spawnhealth", "seestate", "seesound", "reactiontime", "attacksound",
                  "painstate", "painchance", "painsound", "meleestate", "missilestate", "deathstate", "xdeathstate",
                  "deathsound", "speed", "radius", "height", "mass", "damage", "activesound", "flags", "raisestate"]
        self.mobjinfo = []
        body = info_c[info_c.index("mobjinfo_t mobjinfo"):]
        for m in re.finditer(r"\{\s*//\s*(MT_\w+)(.*?)\n\s*\}", body, re.S):
            name = m.group(1)
            values = re.findall(r"^\s*([^\n]*?),?\s*//\s*(\w+)\s*$", m.group(2), re.M)
            rec = {"name": name}
            for value, field in values:
                rec[field] = value.strip().rstrip(",")
            for f in fields:
                rec.setdefault(f, "0")
            self.mobjinfo.append(rec)
        self.mobj_num = {m["name"]: i for i, m in enumerate(self.mobjinfo)}
        self.doomednum = {}
        for m in self.mobjinfo:
            try:
                dn = int(m["doomednum"])
            except ValueError:
                continue
            if dn > 0:
                self.doomednum[dn] = m["name"]

        sfx_block = sounds_c[sounds_c.index("sfxinfo_t S_sfx[]"):]
        self.sfx_names = re.findall(r'\{\s*"(\w+)"', sfx_block[:sfx_block.index("};")])
        self.sfx_num = {n: i for i, n in enumerate(self.sfx_names)}
        mus_block = sounds_c[sounds_c.index("musicinfo_t S_music[]"):]
        self.music_names = re.findall(r'\{\s*"(\w+)"', mus_block[:mus_block.index("};")])

    def state_closure(self, start):
        """All states reachable from a state through 'next'."""
        out = []
        seen = set()
        stack = [start]
        while stack:
            s = stack.pop()
            if s in seen or s == "S_NULL" or s not in self.state_num:
                continue
            seen.add(s)
            out.append(s)
            stack.append(self.states[self.state_num[s]]["next"])
        return out

    def type_states(self, mt):
        info = self.mobjinfo[self.mobj_num[mt]]
        states = []
        for f in ("spawnstate", "seestate", "painstate", "meleestate", "missilestate", "deathstate", "xdeathstate",
                  "raisestate"):
            v = info[f]
            if v.startswith("S_"):
                states += self.state_closure(v)
        return states


# Things an action function can spawn (p_enemy.c / p_pspr.c), and drops on death (P_KillMobj).
ACTION_SPAWNS = {
    "A_TroopAttack": ["MT_TROOPSHOT"], "A_HeadAttack": ["MT_HEADSHOT"], "A_BruisAttack": ["MT_BRUISERSHOT"],
    "A_SkelMissile": ["MT_TRACER"], "A_Tracer": ["MT_SMOKE", "MT_PUFF"], "A_FatAttack1": ["MT_FATSHOT"],
    "A_FatAttack2": ["MT_FATSHOT"], "A_FatAttack3": ["MT_FATSHOT"], "A_BspiAttack": ["MT_ARACHPLAZ"],
    "A_CyberAttack": ["MT_ROCKET"], "A_PainAttack": ["MT_SKULL"], "A_PainDie": ["MT_SKULL"],
    "A_VileTarget": ["MT_FIRE"], "A_BrainSpit": ["MT_SPAWNSHOT"],
    "A_SpawnFly": ["MT_SPAWNFIRE", "MT_TROOP", "MT_SERGEANT", "MT_SHADOWS", "MT_PAIN", "MT_HEAD", "MT_VILE",
                   "MT_UNDEAD", "MT_BABY", "MT_FATSO", "MT_KNIGHT", "MT_BRUISER"],
    "A_BrainScream": ["MT_ROCKET"], "A_BrainExplode": ["MT_ROCKET"],
    "A_PosAttack": ["MT_PUFF", "MT_BLOOD"], "A_SPosAttack": ["MT_PUFF", "MT_BLOOD"],
    "A_CPosAttack": ["MT_PUFF", "MT_BLOOD"],
}
DROPS = {"MT_POSSESSED": ["MT_CLIP"], "MT_SHOTGUY": ["MT_SHOTGUN"], "MT_CHAINGUY": ["MT_CHAINGUN"],
         "MT_WOLFSS": ["MT_CLIP"]}
# Always present in a level: the player and everything the player's weapons and the world can create.
ALWAYS_TYPES = ["MT_PLAYER", "MT_PUFF", "MT_BLOOD", "MT_TFOG", "MT_IFOG", "MT_ROCKET", "MT_PLASMA", "MT_BFG",
                "MT_EXTRABFG", "MT_TELEPORTMAN"]
WEAPON_SPRITES = ["PUNG", "PISG", "PISF", "SHTG", "SHTF", "SHT2", "CHGG", "CHGF", "MISG", "MISF", "SAWG", "PLSG",
                  "PLSF", "BFGG", "BFGF"]

# Sounds every level needs: weapons, player, world and menu.
COMMON_SFX = """pistol shotgn sgcock dshtgn dbopn dbcls dbload plasma bfg sawup sawidl sawful sawhit rlaunc rxplod
firsht firxpl pstart pstop doropn dorcls stnmov swtchn swtchx plpain pldeth pdiehi oof noway slop punch itemup wpnup
getpow telept bdopn bdcls itmbk barexp radio tink""".split()

# Extra sounds started directly by action functions (in addition to the mobjinfo sounds).
ACTION_SOUNDS = {
    "A_PosAttack": ["pistol"], "A_SPosAttack": ["shotgn"], "A_CPosAttack": ["shotgn"],
    "A_TroopAttack": ["claw"], "A_BruisAttack": ["claw"], "A_SkelWhoosh": ["skeswg"], "A_SkelFist": ["skepch"],
    "A_VileChase": ["slop"], "A_VileStart": ["vilatk"], "A_StartFire": ["flamst"], "A_FireCrackle": ["flame"],
    "A_VileAttack": ["barexp"], "A_FatRaise": ["manatk"], "A_XScream": ["slop"], "A_Hoof": ["hoof"],
    "A_Metal": ["metal"], "A_BabyMetal": ["bspwlk"], "A_BrainAwake": ["bossit"], "A_BrainPain": ["bospn"],
    "A_BrainScream": ["bosdth"], "A_BrainSpit": ["bospit"], "A_SpawnSound": ["boscub", "telept"],
    "A_SpawnFly": ["telept"], "A_PlayerScream": ["pdiehi", "pldeth"],
}
SOUND_VARIANTS = [("posit1", "posit2", "posit3"), ("bgsit1", "bgsit2"), ("podth1", "podth2", "podth3"),
                  ("bgdth1", "bgdth2")]


def type_closure(info, types):
    result = set()
    stack = list(types)
    while stack:
        t = stack.pop()
        if t in result or t not in info.mobj_num:
            continue
        result.add(t)
        for s in info.type_states(t):
            act = info.states[info.state_num[s]]["action"]
            for spawned in ACTION_SPAWNS.get(act, []):
                stack.append(spawned)
        for d in DROPS.get(t, []):
            stack.append(d)
    return result


def type_sounds(info, mt):
    rec = info.mobjinfo[info.mobj_num[mt]]
    out = set()
    for field in ("seesound", "attacksound", "painsound", "deathsound", "activesound"):
        v = rec[field]
        if v.startswith("sfx_") and v != "sfx_None":
            out.add(v[4:])
    for group in SOUND_VARIANTS:
        if out & set(group):
            out |= set(group)
    for s in info.type_states(mt):
        act = info.states[info.state_num[s]]["action"]
        out |= set(ACTION_SOUNDS.get(act, []))
    return out


def map_types(info, mapdata):
    """Thing types spawned by a map on any skill (single player and co-op starts are irrelevant)."""
    types = set()
    for (x, y, angle, typ, flags) in mapdata.things:
        if flags & 16:                 # multiplayer only
            continue
        mt = info.doomednum.get(typ)
        if mt:
            types.add(mt)
    return types
