/* r_ps1.c - Doom's 3D view on the PlayStation GPU
 *
 * The BSP is walked front to back. Every visited subsector gets two ordering table slots (geometry
 * and sprites); nearer subsectors are drawn later, which gives a painter's order without a depth
 * buffer. View space is in 1/16 map units: x right, y up, z forward.
 *
 * Walls are cut at texture tile edges (the GPU cannot repeat a texture) and finer near the viewer
 * (affine texture mapping). Floors and ceilings are the convex subsector polygons from the
 * converter, cut at run time into cells of 64/128/192 units (finer when near) and drawn with the
 * GPU texture window, which repeats the 64x64 flat inside each cell. Sky ceilings and sky walls are
 * mapped in screen space like Doom's sky.
 */
#include "doomdef.h"
#include "doomstat.h"
#include "i_system.h"
#include "z_zone.h"
#include "w_wad.h"
#include "r_local.h"
#include "r_sky.h"
#include "p_local.h"
#include "psx.h"
#include "m_bbox.h"
#include <inline_c.h>

/* inline_c.h leaves placeholders for DMPSX (a DOS tool) in the GTE command macros:
 * use the real COP2 instruction words instead */
#undef gte_rtps
#define gte_rtps() __asm__ volatile ("nop; nop; .word 0x4A180001")
#undef gte_rtpt
#define gte_rtpt() __asm__ volatile ("nop; nop; .word 0x4A280030")
#undef gte_stsz3
#define gte_stsz3(r0, r1, r2) __asm__ volatile ("swc2 $17, 0(%0); swc2 $18, 0(%1); swc2 $19, 0(%2)" \
                                                : : "r"(r0), "r"(r1), "r"(r2) : "memory")

#define INVERSECOLORMAP 32

extern int numtextures;
extern int numflats;

#define CENTERX 160
#define CENTERY 104
#define FOCALX 160
#define FOCALY 192
#define ZNEAR 64
#define WALLEXT 16

#define MAXWCOLS 96
#define MAXWROWS 48
#define MAXVISSPRITES 128
#define MAXVISSECTORS 512

typedef struct {
    int x, y, z;
    int u, v;
} rvert_t;

typedef struct {
    short x, y;
    unsigned char u, v, c, pad;
} svert_t;

typedef struct {
    int x, z, u, sx, inv;
    int tile;                   /* texture tile of the span that starts here (u, 1/16 texel) */
    int light;
} wcol_t;

typedef struct {
    int slot, z;
    int x1, y1, x2, y2;
    int lump, flip, color, mode;
    const unsigned char *rec;
} psxsprite_t;

/* level data */
static dtexture_t *ltex;
static short *ltexmap;
static int numltex;
static dtexture_t *lflat;
static short *lflatmap;
static int numlflat;
static dpolyindex_t *ssindex;
static short *ssverts;
static int polyshift;
static unsigned short *seglen;
static short *ssbox;                /* per subsector: top, bottom, left, right (map units) */
static int *ssstamp;                /* frame << 12 | visit index */
static int numpolyss;

unsigned char *spritedata_level;
long *spriteofs_level;
dsprvram_t *spritevram_level;
int numspritevram_level;
unsigned char *spritedata_weapons;
long *spriteofs_weapons;
static unsigned char *spritedata_screen;
static long *spriteofs_screen;

/* view */
static int vx16, vy16, vz16;
static int vsin, vcos;
static int r_extralight;
static int r_fixedmap;
static int skyu16;
static mobj_t *viewmobj;
static int curslot;
static int curslot_floor, curslot_ceil;
static int visitcount;
static int stampbase;

static unsigned char solidcol[SCREENW];
static int solidcount;
#define MAXPOLY 144
static rvert_t clipA[MAXPOLY], clipB[MAXPOLY];
static wcol_t wcols[MAXWCOLS];
static int numwcols;
static int wrowz[MAXWROWS];
static int wrowtile[MAXWROWS];
static int wrowva[MAXWROWS], wrowvb[MAXWROWS];    /* v at the top/bottom of a row, tile relative */
static int numwrows;
static psxsprite_t psxsprites[MAXVISSPRITES];
static psxsprite_t *vissorted[MAXVISSPRITES];
static int numvissprites;
static sector_t *vissectors[MAXVISSECTORS];
static int numvissectors;
static int skydrawn;

int r_stats_polys, r_stats_subsectors, r_stats_sprites;
#ifdef TEST
int r_debugframe;
#define RDEBUG(args) do { if (r_debugframe) printf args; } while (0)
#else
#define RDEBUG(args)
#endif
int r_time_bsp, r_time_flats, r_time_segs, r_time_sprites;
int r_cnt_cells, r_cnt_fast, r_cnt_slow, r_cnt_verts, r_cnt_cellsize[3], r_cnt_split;
int r_ft_gte, r_ft_emit, r_ft_split, r_ft_cell, r_ft_bbox, r_ft_setup;
#ifdef PROFILE_FINE
#define FT_START(v) int v = GPU_Fine()
#define FT_END(v, acc) acc += (GPU_Fine() - v) & 0xffff
#else
#define FT_START(v)
#define FT_END(v, acc)
#endif

/* ------------------------------------------------------------------ level setup */
const unsigned char *R_SpriteRecord(int lump)
{
    long ofs;
    if (lump < 0 || lump >= numspritelumps_global) {
        return NULL;
    }
    if (spriteofs_screen && spriteofs_screen[lump] >= 0) {
        return spritedata_screen + spriteofs_screen[lump];
    }
    if (spriteofs_level) {
        ofs = spriteofs_level[lump];
        if (ofs >= 0) {
            return spritedata_level + ofs;
        }
        if (ofs <= -2 && -2 - ofs < numspritevram_level) {
            return (const unsigned char *)&spritevram_level[-2 - ofs];
        }
    }
    if (spriteofs_weapons && spriteofs_weapons[lump] >= 0) {
        return spritedata_weapons + spriteofs_weapons[lump];
    }
    return NULL;
}

void R_InitWeapons(void)
{
    dsprdata_t *sd = (dsprdata_t *)W_PackEntry(PACK_COMMON, "WEAPONS", NULL);
    spriteofs_weapons = (long *)(sd + 1);
    spritedata_weapons = (unsigned char *)(spriteofs_weapons + sd->numlumps);
}

void R_SetScreenSprites(int enable)
{
    dsprdata_t *sd = enable ? (dsprdata_t *)W_PackEntry(PACK_SCREEN, "SPRITES", NULL) : NULL;
    if (sd) {
        spriteofs_screen = (long *)(sd + 1);
        spritedata_screen = (unsigned char *)(spriteofs_screen + sd->numlumps);
    } else {
        spriteofs_screen = NULL;
        spritedata_screen = NULL;
    }
}

void R_ClearLevelData(void)
{
    spriteofs_level = NULL;
    spritedata_level = NULL;
    spritevram_level = NULL;
    numspritevram_level = 0;
    ltex = lflat = NULL;
    ssindex = NULL;
}

void R_LoadLevelData(void)
{
    dtexheader_t *th;
    dpolyheader_t *ph;
    dsprdata_t *sd;
    dmapinfo_t *mi;
    int i, k;

    th = (dtexheader_t *)W_PackEntry(PACK_LEVEL, "TEXTURES", NULL);
    numltex = th->numlocal;
    ltex = (dtexture_t *)(th + 1);
    ltexmap = (short *)(ltex + numltex);
    th = (dtexheader_t *)W_PackEntry(PACK_LEVEL, "FLATS", NULL);
    numlflat = th->numlocal;
    lflat = (dtexture_t *)(th + 1);
    lflatmap = (short *)(lflat + numlflat);
    ph = (dpolyheader_t *)W_PackEntry(PACK_LEVEL, "SSPOLYS", NULL);
    numpolyss = ph->numss;
    polyshift = ph->shift;
    ssindex = (dpolyindex_t *)(ph + 1);
    ssverts = (short *)(ssindex + ph->numss);
    seglen = (unsigned short *)W_PackEntry(PACK_LEVEL, "SEGLEN", NULL);
    sd = (dsprdata_t *)W_PackEntry(PACK_LEVEL, "SPRITES", NULL);
    spriteofs_level = (long *)(sd + 1);
    spritedata_level = (unsigned char *)(spriteofs_level + sd->numlumps);
    spritevram_level = (dsprvram_t *)(spritedata_level + sd->ramsize);
    numspritevram_level = sd->numvram;
    mi = (dmapinfo_t *)W_PackEntry(PACK_LEVEL, "MAPINFO", NULL);
    GPU_SetCachePages(mi->numcachepages, &mi->cachepage[0].x);

    ssbox = (short *)Z_Malloc(numpolyss * 4 * sizeof(short), PU_LEVEL, NULL);
    ssstamp = (int *)Z_Malloc(numpolyss * sizeof(int), PU_LEVEL, NULL);
    for (i = 0; i < numpolyss; i++) {
        short *v = ssverts + 2 * ssindex[i].first;
        int top = -32768, bottom = 32767, left = 32767, right = -32768;
        for (k = 0; k < ssindex[i].count; k++) {
            int x = v[2 * k] >> polyshift, y = v[2 * k + 1] >> polyshift;
            if (x < left) {
                left = x;
            }
            if (x + 1 > right) {
                right = x + 1;
            }
            if (y < bottom) {
                bottom = y;
            }
            if (y + 1 > top) {
                top = y + 1;
            }
        }
        ssbox[4 * i + BOXTOP] = top;
        ssbox[4 * i + BOXBOTTOM] = bottom;
        ssbox[4 * i + BOXLEFT] = left;
        ssbox[4 * i + BOXRIGHT] = right;
        ssstamp[i] = 0;
    }
    stampbase = 0;
    printf("level data: %d textures, %d flats, %d polygons\n", numltex, numlflat, numpolyss);
}

/* A subsector's floor polygon is bounded by the partition lines and can reach past the bbox of its
 * segs, which is all the WAD's node boxes cover: grow the node boxes to the polygons, or the BSP walk
 * culls visible floors (only the renderer reads node boxes). */
static void R_NodeBox(int child, int *box)
{
    int k, b[4];
    node_t *nd;

    box[BOXTOP] = -32768;
    box[BOXBOTTOM] = 32767;
    box[BOXLEFT] = 32767;
    box[BOXRIGHT] = -32768;
    if (child & NF_SUBSECTOR) {
        int ss = child & ~NF_SUBSECTOR;
        if (ss < numpolyss) {
            short *s = &ssbox[4 * ss];
            box[BOXTOP] = s[BOXTOP];
            box[BOXBOTTOM] = s[BOXBOTTOM];
            box[BOXLEFT] = s[BOXLEFT];
            box[BOXRIGHT] = s[BOXRIGHT];
        }
        return;
    }
    nd = &nodes[child];
    for (k = 0; k < 2; k++) {
        int top = (nd->bbox[k][BOXTOP] + FRACUNIT - 1) >> FRACBITS;
        int bottom = nd->bbox[k][BOXBOTTOM] >> FRACBITS;
        int left = nd->bbox[k][BOXLEFT] >> FRACBITS;
        int right = (nd->bbox[k][BOXRIGHT] + FRACUNIT - 1) >> FRACBITS;
        R_NodeBox(nd->children[k], b);
        if (b[BOXTOP] > top) {
            top = b[BOXTOP];
        }
        if (b[BOXBOTTOM] < bottom) {
            bottom = b[BOXBOTTOM];
        }
        if (b[BOXLEFT] < left) {
            left = b[BOXLEFT];
        }
        if (b[BOXRIGHT] > right) {
            right = b[BOXRIGHT];
        }
        nd->bbox[k][BOXTOP] = top << FRACBITS;
        nd->bbox[k][BOXBOTTOM] = bottom << FRACBITS;
        nd->bbox[k][BOXLEFT] = left << FRACBITS;
        nd->bbox[k][BOXRIGHT] = right << FRACBITS;
        if (top > box[BOXTOP]) {
            box[BOXTOP] = top;
        }
        if (bottom < box[BOXBOTTOM]) {
            box[BOXBOTTOM] = bottom;
        }
        if (left < box[BOXLEFT]) {
            box[BOXLEFT] = left;
        }
        if (right > box[BOXRIGHT]) {
            box[BOXRIGHT] = right;
        }
    }
}

void R_FixNodeBoxes(void)
{
    int box[4];
    if (numnodes > 0 && ssbox) {
        R_NodeBox(numnodes - 1, box);
    }
}

static const dtexture_t *R_Tex(int global)
{
    int k;
    if (global <= 0 || global >= numtextures || !ltex) {
        return NULL;
    }
    k = ltexmap[texturetranslation[global]];
    return k >= 0 ? &ltex[k] : NULL;
}

static const dtexture_t *R_Flat(int global)
{
    int k;
    if (global < 0 || global >= numflats || !lflat) {
        return NULL;
    }
    k = lflatmap[flattranslation[global]];
    return k >= 0 ? &lflat[k] : NULL;
}

/* ------------------------------------------------------------------ math helpers */
static __inline__ void R_Transform(int x16, int y16, int *outx, int *outz)
{
    int dx = x16 - vx16;
    int dy = y16 - vy16;
    *outx = (dx * vsin - dy * vcos) >> 12;
    *outz = (dx * vcos + dy * vsin) >> 12;
}

static int R_Ratio16(int a, int b)
{
    while (b > 0x7fff || a > 0x7fff || a < -0x7fff) {
        a >>= 1;
        b >>= 1;
    }
    if (b <= 0) {
        return 0;
    }
    return (a << 16) / b;
}

static int FloorDiv(int a, int b)
{
    if (a >= 0) {
        return a / b;
    }
    return -((-a + b - 1) / b);
}

static int R_StartMap(int lightlevel, int contrast)
{
    int lightnum = (lightlevel >> LIGHTSEGSHIFT) + contrast + r_extralight;
    if (lightnum < 0) {
        lightnum = 0;
    }
    if (lightnum > 15) {
        lightnum = 15;
    }
    return (15 - lightnum) * 4;
}

static __inline__ int R_InvZ(int z)
{
    if (z < ZNEAR) {
        z = ZNEAR;
    }
    return (1 << 24) / z;
}

static __inline__ int R_ProjX(int x, int inv)
{
    return CENTERX + (FixedMul(x * FOCALX, inv) >> 8);
}

static __inline__ int R_ProjY(int y, int inv)
{
    return CENTERY - (FixedMul(y * FOCALY, inv) >> 8);
}

/* Doom's light diminishing: scale = 1280 / z(map units) */
static __inline__ int R_LightInv(int startmap, int inv)
{
    int scale, level;
    if (r_fixedmap) {
        return 128;
    }
    scale = (5 * inv) >> 12;
    if (scale > 23) {
        scale = 23;
    }
    level = startmap - scale;
    if (level < 0) {
        level = 0;
    }
    if (level > 31) {
        level = 31;
    }
    return (32 - level) * 4;
}

static __inline__ int R_Light(int startmap, int z)
{
    int scale, level;
    if (r_fixedmap) {
        return 128;
    }
    if (z < 16) {
        z = 16;
    }
    scale = 20480 / z;
    if (scale > 23) {
        scale = 23;
    }
    level = startmap - scale;
    if (level < 0) {
        level = 0;
    }
    if (level > 31) {
        level = 31;
    }
    return (32 - level) * 4;
}

static __inline__ int R_Outcode(const rvert_t *p)
{
    int code = 0;
    if (p->z < ZNEAR) {
        code |= 1;
    }
    if (p->z + p->x < 0) {
        code |= 2;
    }
    if (p->z - p->x < 0) {
        code |= 4;
    }
    if (13 * p->z - 24 * p->y < 0) {
        code |= 8;
    }
    if (13 * p->z + 24 * p->y < 0) {
        code |= 16;
    }
    return code;
}

/* 1: polygons in GTE view space (1/4 map unit, y down and scaled for the 4:3 pixels, H = FOCALX) */
static int clipspace;

static __inline__ int R_PlaneDist(const rvert_t *p, int plane)
{
    if (clipspace) {
        switch (plane) {
        case 0:
            return p->z - (ZNEAR >> 2);
        case 1:
            return p->z + p->x;
        case 2:
            return p->z - p->x;
        case 3:
            return 13 * p->z + 20 * p->y;
        default:
            return 13 * p->z - 20 * p->y;
        }
    }
    switch (plane) {
    case 0:
        return p->z - ZNEAR;
    case 1:
        return p->z + p->x;
    case 2:
        return p->z - p->x;
    case 3:
        return 13 * p->z - 24 * p->y;
    default:
        return 13 * p->z + 24 * p->y;
    }
}

static void R_Lerp(const rvert_t *a, const rvert_t *b, int t, rvert_t *r)
{
    r->x = a->x + FixedMul(b->x - a->x, t);
    r->y = a->y + FixedMul(b->y - a->y, t);
    r->z = a->z + FixedMul(b->z - a->z, t);
    r->u = a->u + FixedMul(b->u - a->u, t);
    r->v = a->v + FixedMul(b->v - a->v, t);
}

static int R_ClipPolygon(rvert_t *in, int n, int codes, rvert_t **result)
{
    int plane, i, m, dp, dq;
    rvert_t *src = in;
    rvert_t *dst = clipA;
    rvert_t *p, *q;

    for (plane = 0; plane < 5; plane++) {
        if (!(codes & (1 << plane))) {
            continue;
        }
        m = 0;
        p = &src[n - 1];
        dp = R_PlaneDist(p, plane);
        for (i = 0; i < n; i++) {
            q = &src[i];
            dq = R_PlaneDist(q, plane);
            if (dp >= 0) {
                if (dq >= 0) {
                    dst[m++] = *q;
                } else {
                    R_Lerp(p, q, R_Ratio16(dp, dp - dq), &dst[m++]);
                }
            } else if (dq >= 0) {
                R_Lerp(q, p, R_Ratio16(dq, dq - dp), &dst[m++]);
                dst[m++] = *q;
            }
            if (m > MAXPOLY - 4) {
                return 0;
            }
            p = q;
            dp = dq;
        }
        n = m;
        if (n < 3) {
            return 0;
        }
        src = dst;
        dst = (dst == clipA) ? clipB : clipA;
    }
    *result = src;
    return n;
}

/* ------------------------------------------------------------------ primitive output */
/* fan of gouraud-textured quads/triangles from vertex 0, written as whole words */
#define RGBW(c, code) ((unsigned long)(c) * 0x010101u | ((unsigned long)(code) << 24))
#define XYW(sv) (((unsigned long)(unsigned short)(sv).x) | ((unsigned long)(unsigned short)(sv).y << 16))
#define UVW(sv, hi) ((unsigned long)(sv).u | ((unsigned long)(sv).v << 8) | ((unsigned long)(hi) << 16))

static void R_EmitGT(svert_t *s, int n, int tpage, int clut, int slot)
{
    int i;
    unsigned long *p;
    u_long *o = ot + slot;
    unsigned long w0c = RGBW(s[0].c, 0x3c), w0xy = XYW(s[0]), w0uv = UVW(s[0], clut);

    for (i = 1; i + 2 < n; i += 2) {
        p = (unsigned long *)R_AllocPrim(13 * 4);
        if (!p) {
            return;
        }
        /* vertex order 0, i, i+2, i+1 (the GPU's quad layout) */
        p[1] = w0c;
        p[2] = w0xy;
        p[3] = w0uv;
        p[4] = RGBW(s[i].c, 0);
        p[5] = XYW(s[i]);
        p[6] = UVW(s[i], tpage);
        p[7] = RGBW(s[i + 2].c, 0);
        p[8] = XYW(s[i + 2]);
        p[9] = UVW(s[i + 2], 0);
        p[10] = RGBW(s[i + 1].c, 0);
        p[11] = XYW(s[i + 1]);
        p[12] = UVW(s[i + 1], 0);
        p[0] = (12 << 24) | (*o & 0xffffff);
        *o = (*o & 0xff000000) | ((unsigned long)p & 0xffffff);
        r_stats_polys++;
    }
    if (i + 1 < n) {
        p = (unsigned long *)R_AllocPrim(10 * 4);
        if (!p) {
            return;
        }
        p[1] = RGBW(s[0].c, 0x34);
        p[2] = w0xy;
        p[3] = w0uv;
        p[4] = RGBW(s[i].c, 0);
        p[5] = XYW(s[i]);
        p[6] = UVW(s[i], tpage);
        p[7] = RGBW(s[i + 1].c, 0);
        p[8] = XYW(s[i + 1]);
        p[9] = UVW(s[i + 1], 0);
        p[0] = (9 << 24) | (*o & 0xffffff);
        *o = (*o & 0xff000000) | ((unsigned long)p & 0xffffff);
        r_stats_polys++;
    }
}

static __inline__ int ClampUV(int value)
{
    if (value < 0) {
        return 0;
    }
    if (value > 255) {
        return 255;
    }
    return value;
}

/* Clip, project and emit a textured, distance-lit polygon. u,v in 1/16 texel, tile local. */
static void R_DrawPoly(rvert_t *v, int n, const dtexture_t *tex, int startmap, int wrap)
{
    int i, code, codes_or = 0, codes_and = 0x1f, shift = 4 + tex->shift;
    rvert_t *pv = v;
    static svert_t sv[MAXPOLY];

    for (i = 0; i < n; i++) {
        code = R_Outcode(&v[i]);
        codes_or |= code;
        codes_and &= code;
    }
    if (codes_and) {
        return;
    }
    if (codes_or) {
        n = R_ClipPolygon(v, n, codes_or, &pv);
        RDEBUG(("      clip codes %x -> %d\n", codes_or, n));
        if (n < 3) {
            return;
        }
    }
    RDEBUG(("      drawpoly n %d codes_and %x\n", n, codes_and));
    for (i = 0; i < n; i++) {
        int inv = R_InvZ(pv[i].z);
        sv[i].x = R_ProjX(pv[i].x, inv);
        sv[i].y = R_ProjY(pv[i].y, inv);
        if (wrap) {
            /* the texture window supplies the flat's position; u,v only need the low 6 bits */
            sv[i].u = ClampUV((pv[i].u + 8) >> 4);
            sv[i].v = ClampUV((pv[i].v + 8) >> 4);
        } else {
            sv[i].u = ClampUV(tex->u + ((pv[i].u + (1 << (shift - 1))) >> shift));
            sv[i].v = ClampUV(tex->v + ((pv[i].v + (1 << (shift - 1))) >> shift));
        }
        sv[i].c = R_LightInv(startmap, inv);
    }
    R_EmitGT(sv, n, tex->tpage, tex->clut, curslot);
}

typedef struct {
    u_long tag;
    u_long code;
} DR_CMD1;

/* GP0(E2h) texture window: repeat u/v inside the 64x64 flat at (u, v) of its page; NULL = off */
static void R_AddTexWindow(const dtexture_t *flat, int slot)
{
    DR_CMD1 *p = (DR_CMD1 *)R_AllocPrim(sizeof(DR_CMD1));
    if (!p) {
        return;
    }
    setlen(p, 1);
    if (flat) {
        p->code = 0xE2000000 | ((flat->v >> 3) << 15) | ((flat->u >> 3) << 10) | (0x18 << 5) | 0x18;
    } else {
        p->code = 0xE2000000;
    }
    addPrim(ot + slot, p);
}

/* ------------------------------------------------------------------ sky */
typedef struct {
    int x, y;
} spt_t;

static void R_SplitScreen(spt_t *in, int n, int vertical, int coord, spt_t *lo, int *nlo, spt_t *hi, int *nhi)
{
    int i, a, b, ca, cb;
    spt_t *p, *q;
    *nlo = 0;
    *nhi = 0;
    for (i = 0; i < n; i++) {
        p = &in[i];
        q = &in[(i + 1) % n];
        ca = vertical ? p->x : p->y;
        cb = vertical ? q->x : q->y;
        if (ca < coord) {
            lo[(*nlo)++] = *p;
        } else {
            hi[(*nhi)++] = *p;
        }
        if ((ca < coord) != (cb < coord)) {
            spt_t r;
            if (vertical) {
                a = p->y;
                b = q->y;
                r.x = coord;
                r.y = a + (b - a) * (coord - ca) / (cb - ca);
            } else {
                a = p->x;
                b = q->x;
                r.y = coord;
                r.x = a + (b - a) * (coord - ca) / (cb - ca);
            }
            lo[(*nlo)++] = r;
            hi[(*nhi)++] = r;
        }
    }
}

static __inline__ int SkyU(int x)
{
    return skyu16 + ((CENTERX - x) * 205) / 16;
}

static __inline__ int SkyV(int y)
{
    return 1600 + (((y - CENTERY) * 54613) >> 12);     /* * 40 / 3 */
}

static void R_EmitSkyPiece(spt_t *p, int n)
{
    int i, cx = 0, cy = 0, tileu, tilev, u, v;
    static svert_t sv[MAXPOLY];
    const dtexture_t *sky = R_Tex(skytexture);
    int c = r_fixedmap == INVERSECOLORMAP ? 96 : 128;

    if (n < 3 || !sky) {
        return;
    }
    {
        int x0 = p[0].x, x1 = p[0].x, y0 = p[0].y, y1 = p[0].y;
        for (i = 1; i < n; i++) {
            if (p[i].x < x0) {
                x0 = p[i].x;
            } else if (p[i].x > x1) {
                x1 = p[i].x;
            }
            if (p[i].y < y0) {
                y0 = p[i].y;
            } else if (p[i].y > y1) {
                y1 = p[i].y;
            }
        }
        cx = (x0 + x1) >> 1;
        cy = (y0 + y1) >> 1;
    }
    tileu = (SkyU(cx) >> 12) << 12;
    tilev = (SkyV(cy) >> 11) << 11;
    for (i = 0; i < n; i++) {
        u = (SkyU(p[i].x) - tileu) >> 4;
        v = (SkyV(p[i].y) - tilev) >> 4;
        if (u < 0) {
            u = 0;
        }
        if (u > 255) {
            u = 255;
        }
        if (v < 0) {
            v = 0;
        }
        if (v > 127) {
            v = 127;
        }
        sv[i].x = p[i].x;
        sv[i].y = p[i].y;
        sv[i].u = ClampUV(sky->u + u);
        sv[i].v = ClampUV(sky->v + v);
        sv[i].c = c;
    }
    R_EmitGT(sv, n, sky->tpage, sky->clut, curslot);
}

static void R_SkyScreenPoly(spt_t *pts, int n, int xmin, int xmax)
{
    int i, m, wrapx, split, wrapy;
    static spt_t a[MAXPOLY], b[MAXPOLY], c[MAXPOLY], d[MAXPOLY];
    int na, nb, nc, nd;
#ifdef TEST
    if (r_debugframe) {
        int k, ymin = 9999, ymax = -9999;
        for (k = 0; k < n; k++) {
            if (pts[k].y < ymin) ymin = pts[k].y;
            if (pts[k].y > ymax) ymax = pts[k].y;
        }
        printf("  skypoly n=%d x %d..%d y %d..%d slot %d\n", n, xmin, xmax, ymin, ymax, curslot);
    }
#endif

    if (n > MAXPOLY - 8) {
        n = MAXPOLY - 8;
    }
    skydrawn = 1;
    split = 0;
    m = FloorDiv(SkyU(xmin), 4096);
    wrapx = CENTERX - ((m * 4096 - skyu16) * 16) / 205;
    if (wrapx > xmin && wrapx < xmax) {
        split = 1;
    }
    if (split) {
        R_SplitScreen(pts, n, 1, wrapx, a, &na, b, &nb);
    } else {
        for (i = 0; i < n; i++) {
            a[i] = pts[i];
        }
        na = n;
        nb = 0;
    }
    wrapy = CENTERY + ((2048 - 1600) * 3) / 40;
    R_SplitScreen(a, na, 0, wrapy, c, &nc, d, &nd);
    R_EmitSkyPiece(c, nc);
    R_EmitSkyPiece(d, nd);
    if (nb) {
        R_SplitScreen(b, nb, 0, wrapy, c, &nc, d, &nd);
        R_EmitSkyPiece(c, nc);
        R_EmitSkyPiece(d, nd);
    }
}

static void R_DrawSkyPoly(rvert_t *v, int n)
{
    int i, code, codes_or = 0, codes_and = 0x1f, xmin, xmax;
    rvert_t *pv = v;
    static spt_t pts[MAXPOLY];

    for (i = 0; i < n; i++) {
        code = R_Outcode(&v[i]);
        codes_or |= code;
        codes_and &= code;
    }
    if (codes_and) {
        return;
    }
    if (codes_or) {
        n = R_ClipPolygon(v, n, codes_or, &pv);
        if (n < 3) {
            return;
        }
    }
    xmin = 9999;
    xmax = -9999;
    for (i = 0; i < n; i++) {
        int inv = R_InvZ(pv[i].z);
        pts[i].x = R_ProjX(pv[i].x, inv);
        pts[i].y = R_ProjY(pv[i].y, inv);
        if (pts[i].x < xmin) {
            xmin = pts[i].x;
        }
        if (pts[i].x > xmax) {
            xmax = pts[i].x;
        }
    }
    R_SkyScreenPoly(pts, n, xmin, xmax);
}

/* ------------------------------------------------------------------ occlusion */
static int R_RangeVisible(int x1, int x2)
{
    int x;
    for (x = x1; x < x2; x++) {
        if (!solidcol[x]) {
            return 1;
        }
    }
    return 0;
}

static void R_MarkSolid(int x1, int x2)
{
    int x;
    for (x = x1; x < x2; x++) {
        if (!solidcol[x]) {
            solidcol[x] = 1;
            solidcount++;
        }
    }
}

static int R_ClipSeg(int ax, int az, int bx, int bz, int *t0, int *t1)
{
    int lo = 0, hi = 65536, plane, da, db, t;
    for (plane = 0; plane < 3; plane++) {
        if (plane == 0) {
            da = az - ZNEAR;
            db = bz - ZNEAR;
        } else if (plane == 1) {
            da = az + ax;
            db = bz + bx;
        } else {
            da = az - ax;
            db = bz - bx;
        }
        if (da < 0 && db < 0) {
            return 0;
        }
        if (da < 0) {
            t = R_Ratio16(-da, db - da);
            if (t > lo) {
                lo = t;
            }
        } else if (db < 0) {
            t = R_Ratio16(da, da - db);
            if (t < hi) {
                hi = t;
            }
        }
    }
    if (lo >= hi) {
        return 0;
    }
    *t0 = lo;
    *t1 = hi;
    return 1;
}

static int R_ProjectX(int x, int z)
{
    int sx = R_ProjX(x, R_InvZ(z));
    if (sx < 0) {
        sx = 0;
    }
    if (sx > SCREENW) {
        sx = SCREENW;
    }
    return sx;
}

static const int checkcoord[12][4] = {
    {3, 0, 2, 1}, {3, 0, 2, 0}, {3, 1, 2, 0}, {0, 0, 0, 0},
    {2, 0, 2, 1}, {0, 0, 0, 0}, {3, 1, 3, 0}, {0, 0, 0, 0},
    {2, 0, 3, 1}, {2, 1, 3, 1}, {2, 1, 3, 0}, {0, 0, 0, 0}
};

/* bbox in map units */
static int R_CheckBBoxMap(int top, int bottom, int left, int right)
{
    int boxx, boxy, boxpos, ax, az, bx, bz, t0, t1, sx1, sx2, px, py;
    int bbox[4];

    bbox[BOXTOP] = top;
    bbox[BOXBOTTOM] = bottom;
    bbox[BOXLEFT] = left;
    bbox[BOXRIGHT] = right;
    px = vx16 >> 4;
    py = vy16 >> 4;
    if (px > left - 16 && px < right + 16 && py > bottom - 16 && py < top + 16) {
        return 1;
    }
    if (px <= left) {
        boxx = 0;
    } else if (px < right) {
        boxx = 1;
    } else {
        boxx = 2;
    }
    if (py >= top) {
        boxy = 0;
    } else if (py > bottom) {
        boxy = 1;
    } else {
        boxy = 2;
    }
    boxpos = (boxy << 2) + boxx;
    if (boxpos == 5) {
        return 1;
    }
    R_Transform(bbox[checkcoord[boxpos][0]] << 4, bbox[checkcoord[boxpos][1]] << 4, &ax, &az);
    R_Transform(bbox[checkcoord[boxpos][2]] << 4, bbox[checkcoord[boxpos][3]] << 4, &bx, &bz);
    if (!R_ClipSeg(ax, az, bx, bz, &t0, &t1)) {
        return 0;
    }
    sx1 = R_ProjectX(ax + FixedMul(bx - ax, t0), az + FixedMul(bz - az, t0));
    sx2 = R_ProjectX(ax + FixedMul(bx - ax, t1), az + FixedMul(bz - az, t1));
    if (sx1 > sx2) {
        int tmp = sx1;
        sx1 = sx2;
        sx2 = tmp;
    }
    if (sx2 <= sx1) {
        sx2 = sx1 + 1;
        if (sx2 > SCREENW) {
            sx1 = SCREENW - 1;
            sx2 = SCREENW;
        }
    }
    return R_RangeVisible(sx1, sx2);
}

static int R_CheckBBox(fixed_t *bspcoord)
{
    return R_CheckBBoxMap(bspcoord[BOXTOP] >> FRACBITS, bspcoord[BOXBOTTOM] >> FRACBITS,
                          bspcoord[BOXLEFT] >> FRACBITS, bspcoord[BOXRIGHT] >> FRACBITS);
}

/* ------------------------------------------------------------------ walls */
static void R_WallRows(int zb, int zt, int textop, int texh16, int step16)
{
    int z, v, next, tile;
    numwrows = 0;
    wrowz[numwrows++] = zt;
    z = zt;
    while (z > zb && numwrows < MAXWROWS - 3) {
        v = textop - z;
        tile = FloorDiv(v, texh16) * texh16;
        wrowtile[numwrows - 1] = tile;
        next = tile + (FloorDiv(v - tile, step16) + 1) * step16;
        if (next > tile + texh16) {
            next = tile + texh16;
        }
        z = textop - next;
        if (z <= zb) {
            break;
        }
        wrowz[numwrows++] = z;
    }
    wrowz[numwrows++] = zb;
    for (z = 0; z + 1 < numwrows; z++) {
        wrowva[z] = textop - wrowz[z] - wrowtile[z];
        wrowvb[z] = textop - wrowz[z + 1] - wrowtile[z];
    }
}

static void R_EmitWallQuad(int i, int j, const dtexture_t *tex, int textop, int startmap)
{
    wcol_t *c0 = &wcols[i];
    wcol_t *c1 = &wcols[i + 1];
    int shift = 4 + tex->shift, half = 1 << (shift - 1);
    int tileu = c0->tile;
    int va = wrowva[j], vb = wrowvb[j];
    /* a span that ends on the edge of a tile stops one texel short: the GPU's interpolation can step
     * just past the last texel and would show a line of whatever lies next to the texture in VRAM */
    int ulast = (tex->width << 4) - (1 << shift) - 1, vlast = (tex->height << 4) - (1 << shift) - 1;
    int ua = c0->u - tileu, ub = c1->u - tileu;
    int ya0 = wrowz[j] - vz16, yb0 = wrowz[j + 1] - vz16;
    int sy00, sy01, sy10, sy11, ymin, ymax;
    svert_t sv[4];

    if (ub > ulast) {
        ub = ulast;
    }
    if (vb > vlast) {
        vb = vlast;
    }
    sy00 = R_ProjY(ya0, c0->inv);
    sy01 = R_ProjY(yb0, c0->inv);
    sy10 = R_ProjY(ya0, c1->inv);
    sy11 = R_ProjY(yb0, c1->inv);
    ymin = sy00 < sy10 ? sy00 : sy10;
    ymax = sy01 > sy11 ? sy01 : sy11;
    if (ymax < 0 || ymin > VIEWH) {
        return;
    }
    if (ymin < -150 || ymax > VIEWH + 150) {
        rvert_t q[4];
        q[0].x = c0->x;
        q[0].y = ya0;
        q[0].z = c0->z;
        q[0].u = c0->u - tileu;
        q[0].v = va;
        q[1].x = c1->x;
        q[1].y = ya0;
        q[1].z = c1->z;
        q[1].u = c1->u - tileu;
        q[1].v = va;
        q[2].x = c1->x;
        q[2].y = yb0;
        q[2].z = c1->z;
        q[2].u = c1->u - tileu;
        q[2].v = vb;
        q[3].x = c0->x;
        q[3].y = yb0;
        q[3].z = c0->z;
        q[3].u = c0->u - tileu;
        q[3].v = vb;
        R_DrawPoly(q, 4, tex, startmap, 0);
        return;
    }
    sv[0].x = c0->sx;
    sv[0].y = sy00;
    sv[1].x = c1->sx;
    sv[1].y = sy10;
    sv[2].x = c1->sx;
    sv[2].y = sy11;
    sv[3].x = c0->sx;
    sv[3].y = sy01;
    sv[0].u = sv[3].u = ClampUV(tex->u + ((ua + half) >> shift));
    sv[1].u = sv[2].u = ClampUV(tex->u + ((ub + half) >> shift));
    sv[0].v = sv[1].v = ClampUV(tex->v + ((va + half) >> shift));
    sv[2].v = sv[3].v = ClampUV(tex->v + ((vb + half) >> shift));
    sv[0].c = sv[3].c = c0->light;
    sv[1].c = sv[2].c = c1->light;
    R_EmitGT(sv, 4, tex->tpage, tex->clut, curslot);
}

/* Wall columns: at texture tile edges, and wherever the depth has grown/shrunk by a third since the
 * last column (that is where the GPU's affine texture mapping starts to show) */
static void R_WallColumns(int ax, int az, int bx, int bz, int pax, int paz, int pbx, int pbz,
                          int u0, int len16, int ua, int ub, int texw16)
{
    int u, t, tile, next, z, dz, uz;
    wcol_t *c;

    numwcols = 0;
    c = &wcols[numwcols++];
    c->x = pax;
    c->z = paz;
    c->u = ua;
    c->inv = R_InvZ(paz);
    c->sx = R_ProjX(pax, c->inv);
    u = ua;
    z = paz;
    dz = bz - az;
    while (numwcols < MAXWCOLS - 1) {
        tile = FloorDiv(u, texw16) * texw16;
        wcols[numwcols - 1].tile = tile;
        next = tile + texw16;
        /* depth limit: z * 4/3 (or 3/4) along the seg */
        if (dz > 16 || dz < -16) {
            int target = dz > 0 ? z + (z >> 2) + (z >> 4) : z - (z >> 2);
            int tt = R_Ratio16(target - az, dz);
            uz = u0 + FixedMul(len16, tt);
            if (uz < next && uz > u + 16) {
                next = uz;
            }
        }
        if (next >= ub) {
            break;
        }
        u = next;
        t = R_Ratio16(u - u0, len16);
        c = &wcols[numwcols++];
        c->x = ax + FixedMul(bx - ax, t);
        c->z = az + FixedMul(bz - az, t);
        if (c->z < ZNEAR) {
            c->z = ZNEAR;
        }
        z = c->z;
        c->u = u;
        c->inv = R_InvZ(c->z);
        c->sx = R_ProjX(c->x, c->inv);
        if (c->sx < 0) {
            c->sx = 0;
        } else if (c->sx > SCREENW) {
            c->sx = SCREENW;
        }
    }
    wcols[numwcols - 1].tile = FloorDiv(wcols[numwcols - 1].u, texw16) * texw16;
    c = &wcols[numwcols++];
    c->tile = 0;
    c->x = pbx;
    c->z = pbz;
    c->u = ub;
    c->inv = R_InvZ(pbz);
    c->sx = R_ProjX(pbx, c->inv);
}

typedef struct {
    int ax, az, bx, bz;
    int pax, paz, pbx, pbz;
    int u0, len16, ua, ub;
    int nearz;
} segview_t;

/* zb..zt is the wall; extb/extt extend it a little past the floor/ceiling so the flats meet it without
 * gaps: the extensions repeat the edge row of texels instead of running into the next tile */
static void R_DrawWallPart(segview_t *sg, int zb, int zt, int textop, const dtexture_t *tex, int startmap,
                           int extb, int extt)
{
    int i, j, stepv, w16, h16;

    if (zt <= zb || !tex) {
        return;
    }
    w16 = tex->width << 4;
    h16 = tex->height << 4;
    stepv = h16;
    if (sg->nearz < 96 * 16 && stepv > 64 * 16) {
        stepv = 64 * 16;
    }
    R_WallColumns(sg->ax, sg->az, sg->bx, sg->bz, sg->pax, sg->paz, sg->pbx, sg->pbz,
                  sg->u0, sg->len16, sg->ua, sg->ub, w16);
    for (i = 0; i < numwcols; i++) {
        wcols[i].light = R_LightInv(startmap, wcols[i].inv);
    }
    R_WallRows(zb, zt, textop, h16, stepv);
    if (extt) {
        int v = wrowva[0] < 8 ? 8 : (wrowva[0] > h16 - 8 ? h16 - 8 : wrowva[0]);
        for (j = numwrows; j > 0; j--) {
            wrowz[j] = wrowz[j - 1];
            wrowva[j] = wrowva[j - 1];
            wrowvb[j] = wrowvb[j - 1];
            wrowtile[j] = wrowtile[j - 1];
        }
        numwrows++;
        wrowz[0] = zt + extt;
        wrowva[0] = wrowvb[0] = v;
        wrowtile[0] = wrowtile[1];
    }
    if (extb) {
        int last = numwrows - 2;
        int v = wrowvb[last] < 8 ? 8 : (wrowvb[last] > h16 - 8 ? h16 - 8 : wrowvb[last]);
        wrowz[numwrows] = zb - extb;
        wrowva[numwrows - 1] = wrowvb[numwrows - 1] = v;
        wrowtile[numwrows - 1] = wrowtile[last];
        numwrows++;
    }
    for (i = 0; i + 1 < numwcols; i++) {
        if (wcols[i + 1].sx <= wcols[i].sx) {
            continue;
        }
        for (j = 0; j + 1 < numwrows; j++) {
            R_EmitWallQuad(i, j, tex, textop, startmap);
        }
    }
}

static void R_DrawSkyWall(segview_t *sg, int zb, int zt)
{
    rvert_t q[4];
    if (zt <= zb) {
        return;
    }
    RDEBUG(("  skywall zb %d zt %d\n", zb >> 4, zt >> 4));
    q[0].x = sg->pax;
    q[0].y = zt - vz16;
    q[0].z = sg->paz;
    q[1].x = sg->pbx;
    q[1].y = zt - vz16;
    q[1].z = sg->pbz;
    q[2].x = sg->pbx;
    q[2].y = zb - vz16;
    q[2].z = sg->pbz;
    q[3].x = sg->pax;
    q[3].y = zb - vz16;
    q[3].z = sg->paz;
    q[0].u = q[1].u = q[2].u = q[3].u = 0;
    q[0].v = q[1].v = q[2].v = q[3].v = 0;
    R_DrawSkyPoly(q, 4);
}

static void R_AddSeg(int segnum)
{
    seg_t *seg = &segs[segnum];
    line_t *line = seg->linedef;
    side_t *side = seg->sidedef;
    sector_t *front = seg->frontsector;
    sector_t *back = seg->backsector;
    segview_t sg;
    int t0, t1, sxa, sxb, contrast, startmap;
    int ff, fc, bf, bc, rowoff, textop, solid, texh;
    const dtexture_t *tex;

    if (R_PointOnSegSide(vx16 << 12, vy16 << 12, seg)) {
        return;
    }
    R_Transform(seg->v1->x >> 12, seg->v1->y >> 12, &sg.ax, &sg.az);
    R_Transform(seg->v2->x >> 12, seg->v2->y >> 12, &sg.bx, &sg.bz);
    if (!R_ClipSeg(sg.ax, sg.az, sg.bx, sg.bz, &t0, &t1)) {
        return;
    }
    sg.pax = sg.ax + FixedMul(sg.bx - sg.ax, t0);
    sg.paz = sg.az + FixedMul(sg.bz - sg.az, t0);
    sg.pbx = sg.ax + FixedMul(sg.bx - sg.ax, t1);
    sg.pbz = sg.az + FixedMul(sg.bz - sg.az, t1);
    if (sg.paz < ZNEAR) {
        sg.paz = ZNEAR;
    }
    if (sg.pbz < ZNEAR) {
        sg.pbz = ZNEAR;
    }
    sxa = R_ProjectX(sg.pax, sg.paz);
    sxb = R_ProjectX(sg.pbx, sg.pbz);
    if (sxa >= sxb) {
        return;
    }
    if (!R_RangeVisible(sxa, sxb)) {
        return;
    }
    /* the automap shows lines the player has seen */
    line->flags |= ML_MAPPED;
    sg.nearz = sg.paz < sg.pbz ? sg.paz : sg.pbz;
    sg.u0 = (side->textureoffset + seg->offset) >> 12;
    sg.len16 = seglen[segnum] << 4;
    sg.ua = sg.u0 + FixedMul(sg.len16, t0);
    sg.ub = sg.u0 + FixedMul(sg.len16, t1);

    contrast = 0;
    if (seg->v1->y == seg->v2->y) {
        contrast = -1;
    } else if (seg->v1->x == seg->v2->x) {
        contrast = 1;
    }
    startmap = R_StartMap(front->lightlevel, contrast);
    ff = front->floorheight >> 12;
    fc = front->ceilingheight >> 12;
    rowoff = side->rowoffset >> 12;
    solid = 0;

    if (!back) {
        if (side->midtexture) {
            tex = R_Tex(side->midtexture);
            texh = textureheight[side->midtexture] >> 12;
            textop = (line->flags & ML_DONTPEGBOTTOM) ? ff + texh : fc;
            R_DrawWallPart(&sg, ff, fc, textop + rowoff, tex, startmap, WALLEXT, WALLEXT);
        }
        solid = 1;
    } else {
        bf = back->floorheight >> 12;
        bc = back->ceilingheight >> 12;
        if (bc < fc) {
            if (front->ceilingpic == skyflatnum && back->ceilingpic == skyflatnum) {
                R_DrawSkyWall(&sg, bc, fc);
            } else if (side->toptexture) {
                tex = R_Tex(side->toptexture);
                texh = textureheight[side->toptexture] >> 12;
                textop = (line->flags & ML_DONTPEGTOP) ? fc : bc + texh;
                R_DrawWallPart(&sg, bc > ff ? bc : ff, fc, textop + rowoff, tex, startmap, WALLEXT, WALLEXT);
            }
        }
        if (bf > ff && side->bottomtexture) {
            tex = R_Tex(side->bottomtexture);
            textop = (line->flags & ML_DONTPEGBOTTOM) ? fc : bf;
            R_DrawWallPart(&sg, ff, bf < fc ? bf : fc, textop + rowoff, tex, startmap, WALLEXT, WALLEXT);
        }
        if (side->midtexture) {
            int opentop = fc < bc ? fc : bc;
            int openbottom = ff > bf ? ff : bf;
            int ztop, zbot;
            tex = R_Tex(side->midtexture);
            texh = textureheight[side->midtexture] >> 12;
            textop = (line->flags & ML_DONTPEGBOTTOM) ? openbottom + texh : opentop;
            textop += rowoff;
            ztop = textop < opentop ? textop : opentop;
            zbot = textop - texh;
            if (zbot < openbottom) {
                zbot = openbottom;
            }
            R_DrawWallPart(&sg, zbot, ztop, textop, tex, startmap, 0, 0);
        }
        if (bc <= ff || bf >= fc || bc <= bf) {
            solid = 1;
        }
    }
    if (solid) {
        R_MarkSolid(sxa, sxb);
    }
}

/* ------------------------------------------------------------------ flats */
typedef struct {
    int x, y;
} mpt_t;

static mpt_t fpA[MAXPOLY], fpB[MAXPOLY];

/* keep the part with coordinate >= value (greater) or <= value */
static int R_ClipAxis(mpt_t *in, int n, mpt_t *out, int axis, int value, int greater)
{
    int i, m = 0;
    mpt_t *p = &in[n - 1];
    int dp = (axis ? p->y : p->x) - value;
    if (!greater) {
        dp = -dp;
    }
    for (i = 0; i < n; i++) {
        mpt_t *q = &in[i];
        int dq = (axis ? q->y : q->x) - value;
        if (!greater) {
            dq = -dq;
        }
        if (dp >= 0) {
            if (dq >= 0) {
                out[m++] = *q;
            } else if (dp > 0) {
                /* p in, q out: intersection */
                mpt_t r;
                if (axis) {
                    r.y = value;
                    r.x = p->x + (q->x - p->x) * dp / (dp - dq);
                } else {
                    r.x = value;
                    r.y = p->y + (q->y - p->y) * dp / (dp - dq);
                }
                out[m++] = r;
            }
        } else if (dq >= 0) {
            if (dq > 0) {
                mpt_t r;
                if (axis) {
                    r.y = value;
                    r.x = q->x + (p->x - q->x) * dq / (dq - dp);
                } else {
                    r.x = value;
                    r.y = q->y + (p->y - q->y) * dq / (dq - dp);
                }
                out[m++] = r;
            }
            out[m++] = *q;
        }
        if (m > MAXPOLY - 4) {
            return 0;
        }
        p = q;
        dp = dq;
    }
    return m;
}

/* bounding circle of a cell against the frustum for a plane at view height y */
static int R_CellVisible(int cx, int cz, int r, int y)
{
    int rs = r + (r >> 1);
    if (cz < ZNEAR - r) {
        return 0;
    }
    if (cz + cx < -rs || cz - cx < -rs) {
        return 0;
    }
    if (y < 0) {
        if (13 * (cz + r) < -24 * y) {
            return 0;
        }
    } else if (13 * (cz + r) < 24 * y) {
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ GTE helpers
 * GTE units: 1/4 map unit. Input vectors are (dx, height, dy) relative to a local origin near the
 * polygon, the rotation matrix turns them into view space with y pointing down (scaled by 1.2 for
 * the 4:3 pixel aspect) and the GTE projects with H = FOCALX.
 */
static MATRIX gte_mat;
static unsigned char lightscale[8192];     /* Doom's distance light (scale) from SZ >> 3 */

void R_InitGTE(void)
{
    int i;
    InitGeom();
    SetGeomOffset(CENTERX, CENTERY);
    SetGeomScreen(FOCALX);
    for (i = 0; i < 8192; i++) {
        int s = 5120 / (i * 8 + 4);
        lightscale[i] = s > 23 ? 23 : s;
    }
}

static void R_SetupGTE(void)
{
    gte_mat.m[0][0] = vsin;
    gte_mat.m[0][1] = 0;
    gte_mat.m[0][2] = -vcos;
    gte_mat.m[1][0] = 0;
    gte_mat.m[1][1] = -4915;
    gte_mat.m[1][2] = 0;
    gte_mat.m[2][0] = vcos;
    gte_mat.m[2][1] = 0;
    gte_mat.m[2][2] = vsin;
    gte_SetRotMatrix(&gte_mat);
    /* GTE input is relative to the eye (1/4 map unit), so every polygon shares one exact transform and
     * neighbours project their common vertices to the same pixels */
    gte_mat.t[0] = 0;
    gte_mat.t[1] = 0;
    gte_mat.t[2] = 0;
    gte_SetTransMatrix(&gte_mat);
}

static __inline__ int R_LightZ(int startmap, int sz)
{
    int level;
    if (r_fixedmap) {
        return 128;
    }
    level = startmap - lightscale[(sz >> 3) & 8191];
    if (level < 0) {
        level = 0;
    }
    if (level > 31) {
        level = 31;
    }
    return (32 - level) * 4;
}

#define GTE_BADFLAGS 0x8007e000     /* error summary, SX/SY saturation, divide overflow, SZ limits */

/* project a polygon with the GTE; returns 0 when it needs CPU clipping, -1 when off screen */
static int R_GTEPoly(SVECTOR *v, int n, svert_t *sv, int startmap)
{
    int i, k, xmin = 4096, xmax = -4096, ymin = 4096, ymax = -4096;
    long flag;
    unsigned long sz[3];
    long sxy[3];

    for (i = 0; i < n; i += 3) {
        int m = n - i < 3 ? n - i : 3;
        if (m == 3) {
            gte_ldv3(&v[i], &v[i + 1], &v[i + 2]);
            gte_rtpt();
            gte_stflg(&flag);
            gte_stsxy3(&sxy[0], &sxy[1], &sxy[2]);
            gte_stsz3(&sz[0], &sz[1], &sz[2]);
        } else {
            for (k = 0; k < m; k++) {
                long f;
                gte_ldv0(&v[i + k]);
                gte_rtps();
                gte_stflg(&f);
                gte_stsxy(&sxy[k]);
                gte_stsz(&sz[k]);
                if (k == 0) {
                    flag = f;
                } else {
                    flag |= f;
                }
            }
        }
        if (flag & GTE_BADFLAGS) {
            return 0;
        }
        for (k = 0; k < m; k++) {
            svert_t *s = &sv[i + k];
            if (sz[k] < (ZNEAR >> 2)) {
                return 0;
            }
            s->x = (short)(sxy[k] & 0xffff);
            s->y = (short)(sxy[k] >> 16);
            s->c = R_LightZ(startmap, sz[k]);
            if (s->x < xmin) {
                xmin = s->x;
            }
            if (s->x > xmax) {
                xmax = s->x;
            }
            if (s->y < ymin) {
                ymin = s->y;
            }
            if (s->y > ymax) {
                ymax = s->y;
            }
        }
    }
    if (xmax < 0 || xmin > SCREENW || ymax < 0 || ymin > VIEWH) {
        return -1;
    }
    if (xmax - xmin > 1000 || ymax - ymin > 500) {
        return 0;
    }
    return 1;
}

/* split a convex polygon at an axis line: lo gets coord <= value, hi gets coord >= value */
static void R_SplitX(const mpt_t *in, int n, int value, mpt_t *lo, int *nlo, mpt_t *hi, int *nhi)
{
    const mpt_t *p = &in[n - 1], *q = in, *end = in + n;
    mpt_t *a = lo, *b = hi;
    int dp = p->x - value, dq;

    r_cnt_split += n;
    for (; q < end; p = q++, dp = dq) {
        dq = q->x - value;
        if ((dp ^ dq) < 0 && dp && dq) {
            a->x = b->x = value;
            a->y = b->y = p->y + (q->y - p->y) * dp / (dp - dq);
            a++;
            b++;
        }
        if (dq <= 0) {
            *a++ = *q;
        }
        if (dq >= 0) {
            *b++ = *q;
        }
    }
    *nlo = a - lo;
    *nhi = b - hi;
}

static void R_SplitY(const mpt_t *in, int n, int value, mpt_t *lo, int *nlo, mpt_t *hi, int *nhi)
{
    const mpt_t *p = &in[n - 1], *q = in, *end = in + n;
    mpt_t *a = lo, *b = hi;
    int dp = p->y - value, dq;

    r_cnt_split += n;
    for (; q < end; p = q++, dp = dq) {
        dq = q->y - value;
        if ((dp ^ dq) < 0 && dp && dq) {
            a->y = b->y = value;
            a->x = b->x = p->x + (q->x - p->x) * dp / (dp - dq);
            a++;
            b++;
        }
        if (dq <= 0) {
            *a++ = *q;
        }
        if (dq >= 0) {
            *b++ = *q;
        }
    }
    *nlo = a - lo;
    *nhi = b - hi;
}

static int flat_cell, flat_ox4, flat_oy4, flat_to4, flat_floor16, flat_ceil16, flat_startmap, flat_gte;
static const dtexture_t *flat_ftex, *flat_ctex;

/* Scratchpad (1 KB of fast RAM inside the CPU) for the hot per-vertex arrays of the flat fast path */
#define SP_MAXV 48
#define sp_gv ((SVECTOR *)0x1F800000)
#define sp_sxy ((long *)(0x1F800000 + 8 * SP_MAXV))
#define sp_uv ((unsigned long *)(0x1F800000 + 12 * SP_MAXV))
#define sp_col ((unsigned long *)(0x1F800000 + 16 * SP_MAXV))

/* GTE projection of sp_gv[0..n) into sp_sxy / sp_col; 1 = draw, 0 = needs CPU clipping, -1 = off screen */
static int R_GTEFlat(int n, int startmap)
{
    int i, k, xmin = 4096, xmax = -4096, ymin = 4096, ymax = -4096;
    long flag;
    unsigned long sz[3];

    for (i = 0; i < n; i += 3) {
        int m = n - i < 3 ? n - i : 3;
        if (m == 3) {
            gte_ldv3(&sp_gv[i], &sp_gv[i + 1], &sp_gv[i + 2]);
            gte_rtpt();
            gte_stflg(&flag);
            gte_stsxy3(&sp_sxy[i], &sp_sxy[i + 1], &sp_sxy[i + 2]);
            gte_stsz3(&sz[0], &sz[1], &sz[2]);
        } else {
            for (k = 0; k < m; k++) {
                long f;
                gte_ldv0(&sp_gv[i + k]);
                gte_rtps();
                gte_stflg(&f);
                gte_stsxy(&sp_sxy[i + k]);
                gte_stsz(&sz[k]);
                flag = k ? (flag | f) : f;
            }
        }
        if (flag & GTE_BADFLAGS) {
            return 0;
        }
        for (k = 0; k < m; k++) {
            long w = sp_sxy[i + k];
            int x = (short)(w & 0xffff), y = (short)(w >> 16);
            if (sz[k] < (ZNEAR >> 2)) {
                return 0;
            }
            sp_col[i + k] = R_LightZ(startmap, sz[k]) * 0x010101u;
            if (x < xmin) {
                xmin = x;
            }
            if (x > xmax) {
                xmax = x;
            }
            if (y < ymin) {
                ymin = y;
            }
            if (y > ymax) {
                ymax = y;
            }
        }
    }
    if (xmax < 0 || xmin > SCREENW || ymax < 0 || ymin > VIEWH) {
        return -1;
    }
    if (xmax - xmin > 1000 || ymax - ymin > 500) {
        return 0;
    }
    return 1;
}

/* fan of quads/triangles from the scratchpad arrays */
static void R_EmitFlatFan(int n, int tpage, int clut, int slot)
{
    int i;
    unsigned long *p;
    u_long *o = ot + slot;
    unsigned long c0 = sp_col[0] | (0x3cu << 24), xy0 = sp_sxy[0], uv0 = sp_uv[0] | ((unsigned long)clut << 16);
    unsigned long tp = (unsigned long)tpage << 16;

    for (i = 1; i + 2 < n; i += 2) {
        p = (unsigned long *)R_AllocPrim(13 * 4);
        if (!p) {
            return;
        }
        p[1] = c0;
        p[2] = xy0;
        p[3] = uv0;
        p[4] = sp_col[i];
        p[5] = sp_sxy[i];
        p[6] = sp_uv[i] | tp;
        p[7] = sp_col[i + 2];
        p[8] = sp_sxy[i + 2];
        p[9] = sp_uv[i + 2];
        p[10] = sp_col[i + 1];
        p[11] = sp_sxy[i + 1];
        p[12] = sp_uv[i + 1];
        p[0] = (12 << 24) | (*o & 0xffffff);
        *o = (*o & 0xff000000) | ((unsigned long)p & 0xffffff);
        r_stats_polys++;
    }
    if (i + 1 < n) {
        p = (unsigned long *)R_AllocPrim(10 * 4);
        if (!p) {
            return;
        }
        p[1] = sp_col[0] | (0x34u << 24);
        p[2] = xy0;
        p[3] = uv0;
        p[4] = sp_col[i];
        p[5] = sp_sxy[i];
        p[6] = sp_uv[i] | tp;
        p[7] = sp_col[i + 1];
        p[8] = sp_sxy[i + 1];
        p[9] = sp_uv[i + 1];
        p[0] = (9 << 24) | (*o & 0xffffff);
        *o = (*o & 0xff000000) | ((unsigned long)p & 0xffffff);
        r_stats_polys++;
    }
}

#undef gte_rtv0tr
#define gte_rtv0tr() __asm__ volatile ("nop; nop; .word 0x4A480012")
static MATRIX gte_ident = {{{4096, 0, 0}, {0, 4096, 0}, {0, 0, 4096}}, {0, 0, 0}};

/* A flat cell that needs clipping: rotated by the GTE exactly as the fast path does it, clipped on the
 * CPU in that space and projected by the GTE again, so its edges meet the neighbouring cells' pixels.
 * sp_gv holds the eye-relative vertices of this pass. */
static void R_FlatSlowGTE(int n, const mpt_t *src, int ou, int ov, const dtexture_t *tex)
{
    static rvert_t gv[MAXPOLY];
    static svert_t sv[MAXPOLY];
    rvert_t *pv = gv;
    int i, k, codes_or = 0, codes_and = 0x1f;

    for (i = 0; i < n; i++) {
        short ir[4];
        int code = 0;
        gte_ldv0(&sp_gv[i]);
        gte_rtv0tr();
        gte_stsv(ir);
        gv[i].x = ir[0];
        gv[i].y = ir[1];
        gv[i].z = ir[2];
        gv[i].u = (src[i].x - ou) << (4 - polyshift);
        gv[i].v = (ov - src[i].y) << (4 - polyshift);
        for (k = 0; k < 5; k++) {
            clipspace = 1;
            if (R_PlaneDist(&gv[i], k) < 0) {
                code |= 1 << k;
            }
        }
        codes_or |= code;
        codes_and &= code;
    }
    if (codes_and) {
        clipspace = 0;
        return;
    }
    if (codes_or) {
        n = R_ClipPolygon(gv, n, codes_or, &pv);
    }
    clipspace = 0;
    if (n < 3) {
        return;
    }
    gte_SetRotMatrix(&gte_ident);
    for (i = 0; i < n; i++) {
        SVECTOR v;
        long sxy, sz;
        v.vx = pv[i].x;
        v.vy = pv[i].y;
        v.vz = pv[i].z;
        gte_ldv0(&v);
        gte_rtps();
        gte_stsxy(&sxy);
        gte_stsz(&sz);
        sv[i].x = (short)(sxy & 0xffff);
        sv[i].y = (short)(sxy >> 16);
        sv[i].u = ClampUV((pv[i].u + 8) >> 4);
        sv[i].v = ClampUV((pv[i].v + 8) >> 4);
        sv[i].c = R_LightZ(flat_startmap, sz);
    }
    gte_SetRotMatrix(&gte_mat);
    R_EmitGT(sv, n, tex->tpage, tex->clut, curslot);
}

/* one grid cell of a subsector polygon: floor and ceiling */
static void R_FlatCell(const mpt_t *src, int cnt, int gx, int gy)
{
    static rvert_t fv[MAXPOLY];
    int ccx, ccz, ou, ov, vis = 0, i, pass, one = 1 << polyshift, cell = flat_cell, fast;

    if (cnt < 3) {
        return;
    }
    R_Transform((gx + (cell >> 1)) << 4, (gy + (cell >> 1)) << 4, &ccx, &ccz);
    if (flat_ftex && R_CellVisible(ccx, ccz, (cell * 23) >> 1, flat_floor16)) {
        vis |= 1;
    }
    if (flat_ctex && R_CellVisible(ccx, ccz, (cell * 23) >> 1, flat_ceil16)) {
        vis |= 2;
    }
    RDEBUG(("    cell %d %d size %d cnt %d vis %d ccx %d ccz %d\n", gx, gy, cell, cnt, vis, ccx, ccz));
    if (!vis) {
        return;
    }
    r_cnt_cells++;
#if defined(EXPERIMENT) && EXPERIMENT == 1
    return;
#endif
    ou = gx * one;
    ov = (gy + cell) * one;
    fast = flat_gte && cnt <= SP_MAXV;
    if (fast) {
        for (i = 0; i < cnt; i++) {
            int u = (src[i].x - ou) >> polyshift, v = (ov - src[i].y) >> polyshift;
            sp_gv[i].vx = (src[i].x << flat_to4) - flat_ox4;
            sp_gv[i].vz = (src[i].y << flat_to4) - flat_oy4;
            sp_uv[i] = (u > 255 ? 255 : u) | ((v > 255 ? 255 : v) << 8);
        }
    }
    for (pass = 0; pass < 2; pass++) {
        const dtexture_t *tex = pass ? flat_ctex : flat_ftex;
        int h16 = pass ? flat_ceil16 : flat_floor16, r = 0;
        if (!(vis & (1 << pass))) {
            continue;
        }
        r_cnt_verts += cnt;
        if (fast) {
            short h4 = h16 >> 2;
            for (i = 0; i < cnt; i++) {
                sp_gv[i].vy = h4;
            }
            r = R_GTEFlat(cnt, flat_startmap);
            RDEBUG(("      pass %d gte %d\n", pass, r));
            if (r < 0) {
                continue;
            }
            if (r > 0) {
                r_cnt_fast++;
                R_EmitFlatFan(cnt, tex->tpage, tex->clut, pass ? curslot_ceil : curslot_floor);
                continue;
            }
        }
        /* near the eye, far to the side or a big polygon: clip on the CPU */
        r_cnt_slow++;
        if (fast) {
            int saved = curslot;
            curslot = pass ? curslot_ceil : curslot_floor;
            R_FlatSlowGTE(cnt, src, ou, ov, tex);
            curslot = saved;
            continue;
        }
        for (i = 0; i < cnt; i++) {
            R_Transform(src[i].x << (4 - polyshift), src[i].y << (4 - polyshift), &fv[i].x, &fv[i].z);
            fv[i].y = h16;
            fv[i].u = (src[i].x - ou) << (4 - polyshift);
            fv[i].v = (ov - src[i].y) << (4 - polyshift);
        }
        {
            int saved = curslot;
            curslot = pass ? curslot_ceil : curslot_floor;
            R_DrawPoly(fv, cnt, tex, flat_startmap, 1);
            curslot = saved;
        }
    }
}

static void R_DrawFlatCells(mpt_t *poly, int n, int ss, int floor16, int ceil16, const dtexture_t *ftex,
                            const dtexture_t *ctex, int startmap)
{
    static mpt_t colbuf[2][MAXPOLY], rowbuf[2][MAXPOLY], cellbuf[MAXPOLY], colpoly[MAXPOLY];
    short *box = &ssbox[4 * ss];
    int dx, dy, d, cell, gx, gy, one = 1 << polyshift;
    int left = box[BOXLEFT], right = box[BOXRIGHT], bottom = box[BOXBOTTOM], top = box[BOXTOP];
    int vxm = vx16 >> 4, vym = vy16 >> 4, dh, hmin;
    mpt_t *rest;
    int nrest;

    dx = left - vxm;
    if (vxm - right > dx) {
        dx = vxm - right;
    }
    dy = bottom - vym;
    if (vym - top > dy) {
        dy = vym - top;
    }
    d = dx > dy ? dx : dy;
    if (d < 0) {
        d = 0;
    }
    hmin = ftex ? floor16 : ceil16;
    if (ftex && ctex) {
        int a = floor16 < 0 ? -floor16 : floor16, b = ceil16 < 0 ? -ceil16 : ceil16;
        hmin = a < b ? floor16 : ceil16;
    }
    dh = (hmin < 0 ? -hmin : hmin) >> 4;
    d += dh >> 1;
    /* cells small enough for the affine mapping at this distance; with the texture window a cell
     * may hold up to 256 texels, so the grid starts at the 64-aligned corner of the subsector */
    cell = d < 256 ? 64 : (d < 640 ? 128 : 256);
    r_cnt_cellsize[cell == 64 ? 0 : (cell == 128 ? 1 : 2)]++;

    flat_cell = cell;
    flat_to4 = 2 - polyshift;
    flat_ox4 = vx16 >> 2;
    flat_oy4 = vy16 >> 2;
    flat_gte = left - vxm > -8000 && right - vxm < 8000 && bottom - vym > -8000 && top - vym < 8000;
    flat_floor16 = floor16;
    flat_ceil16 = ceil16;
    flat_ftex = ftex;
    flat_ctex = ctex;
    flat_startmap = startmap;

    /* sweep: split off one column at a time, then one cell at a time from each column */
    rest = poly;
    nrest = n;
    gx = FloorDiv(left, 64) * 64;
    while (nrest >= 3) {
        mpt_t *col, *crest;
        int ncol, ncrest, gy;
        if (gx + cell < right) {
            int nhi;
            mpt_t *hi = (rest == colbuf[0]) ? colbuf[1] : colbuf[0];
            {
                FT_START(ts);
                R_SplitX(rest, nrest, (gx + cell) * one, colpoly, &ncol, hi, &nhi);
                FT_END(ts, r_ft_split);
            }
            col = colpoly;
            rest = hi;
            nrest = nhi;
        } else {
            col = rest;
            ncol = nrest;
            nrest = 0;
        }
        /* rows of this column */
        crest = col;
        ncrest = ncol;
        gy = FloorDiv(bottom, 64) * 64;
        while (ncrest >= 3) {
            if (gy + cell < top) {
                int nlo, nhi;
                mpt_t *hi = (crest == rowbuf[0]) ? rowbuf[1] : rowbuf[0];
                {
                    FT_START(ts);
                    R_SplitY(crest, ncrest, (gy + cell) * one, cellbuf, &nlo, hi, &nhi);
                    FT_END(ts, r_ft_split);
                }
                {
                    FT_START(tc);
                    R_FlatCell(cellbuf, nlo, gx, gy);
                    FT_END(tc, r_ft_cell);
                }
                crest = hi;
                ncrest = nhi;
            } else {
                FT_START(tc);
                R_FlatCell(crest, ncrest, gx, gy);
                FT_END(tc, r_ft_cell);
                ncrest = 0;
            }
            gy += cell;
        }
        gx += cell;
    }
}

/* A sky ceiling only marks where the sky shows: vertices on straight edges can go (a crack would
 * show the sky background anyway), and a polygon in front of the eye is projected with the GTE. */
static void R_DrawSkyCeiling(const mpt_t *poly, int n, int ss, int h16)
{
    static mpt_t corners[MAXPOLY];
    static rvert_t fv[MAXPOLY];
    static spt_t pts[MAXPOLY];
    short *box = &ssbox[4 * ss];
    int i, m = 0;

    for (i = 0; i < n; i++) {
        const mpt_t *a = &poly[i ? i - 1 : n - 1], *b = &poly[i], *c = &poly[i + 1 < n ? i + 1 : 0];
        int abx = (b->x - a->x) >> polyshift, aby = (b->y - a->y) >> polyshift;
        int acx = (c->x - a->x) >> polyshift, acy = (c->y - a->y) >> polyshift;
        int big = acx < 0 ? -acx : acx, cross;
        if ((acy < 0 ? -acy : acy) > big) {
            big = acy < 0 ? -acy : acy;
        }
        if (big > 16383 || abx > 16383 || abx < -16383 || aby > 16383 || aby < -16383) {
            corners[m++] = *b;
            continue;
        }
        cross = abx * acy - aby * acx;
        if (cross < 0) {
            cross = -cross;
        }
        if (cross > 2 * big) {
            corners[m++] = *b;
        }
    }
    if (m < 3) {
        return;
    }
    if (m <= SP_MAXV && box[BOXLEFT] - (vx16 >> 4) > -8000 && box[BOXRIGHT] - (vx16 >> 4) < 8000 &&
        box[BOXBOTTOM] - (vy16 >> 4) > -8000 && box[BOXTOP] - (vy16 >> 4) < 8000) {
        int to4 = 2 - polyshift, r, ex = vx16 >> 2, ey = vy16 >> 2;
        int xmin = 9999, xmax = -9999;
        short h4 = h16 >> 2;
        for (i = 0; i < m; i++) {
            sp_gv[i].vx = (corners[i].x << to4) - ex;
            sp_gv[i].vy = h4;
            sp_gv[i].vz = (corners[i].y << to4) - ey;
        }
        r = R_GTEFlat(m, 0);
        if (r < 0) {
            return;
        }
        if (r > 0) {
            for (i = 0; i < m; i++) {
                long w = sp_sxy[i];
                pts[i].x = (short)(w & 0xffff);
                pts[i].y = (short)(w >> 16);
                if (pts[i].x < xmin) {
                    xmin = pts[i].x;
                }
                if (pts[i].x > xmax) {
                    xmax = pts[i].x;
                }
            }
            R_SkyScreenPoly(pts, m, xmin, xmax);
            return;
        }
    }
    {
        int shift = 4 - polyshift;
        for (i = 0; i < m; i++) {
            R_Transform(corners[i].x << shift, corners[i].y << shift, &fv[i].x, &fv[i].z);
            fv[i].y = h16;
            fv[i].u = 0;
            fv[i].v = 0;
        }
        R_DrawSkyPoly(fv, m);
    }
}

static void R_DrawFlats(subsector_t *sub, int ss)
{
    sector_t *sec = sub->sector;
    int floorh = sec->floorheight >> 12;
    int ceilh = sec->ceilingheight >> 12;
    int dofloor = vz16 > floorh;
    int doceil = vz16 < ceilh;
    int skyceil = sec->ceilingpic == skyflatnum;
    const dtexture_t *ftex = NULL, *ctex = NULL;
    int startmap, i, n;
    static mpt_t poly[MAXPOLY];
    short *v;

    if (!ssindex || ss >= numpolyss) {
        return;
    }
    n = ssindex[ss].count;
    if (n < 3) {
        return;
    }
    if (n > MAXPOLY - 8) {
        n = MAXPOLY - 8;
    }
    if (dofloor) {
        ftex = R_Flat(sec->floorpic);
        if (!ftex || sec->floorpic == skyflatnum) {
            dofloor = 0;
            ftex = NULL;
        }
    }
    if (doceil && !skyceil) {
        ctex = R_Flat(sec->ceilingpic);
        if (!ctex) {
            doceil = 0;
        }
    }
    RDEBUG(("  flats ss %d: floorpic %d ceilpic %d sky %d dofloor %d doceil %d ftex %d ctex %d n %d\n", ss,
            sec->floorpic, sec->ceilingpic, skyflatnum, dofloor, doceil, ftex != NULL, ctex != NULL, n));
    if (!dofloor && !doceil) {
        return;
    }
    v = ssverts + 2 * ssindex[ss].first;
    for (i = 0; i < n; i++) {
        poly[i].x = v[2 * i];
        poly[i].y = v[2 * i + 1];
    }
    startmap = R_StartMap(sec->lightlevel, 0);
    /* in each slot: texture window, polygons, window off (the GPU runs the list in that order) */
    if (ftex) {
        R_AddTexWindow(NULL, curslot_floor);
    }
    if (ctex) {
        R_AddTexWindow(NULL, curslot_ceil);
    }
#if !defined(EXPERIMENT) || EXPERIMENT != 2
    if (ftex || ctex) {
        R_DrawFlatCells(poly, n, ss, floorh - vz16, ceilh - vz16, ftex, ctex, startmap);
    }
#endif
    if (ftex) {
        R_AddTexWindow(ftex, curslot_floor);
    }
    if (ctex) {
        R_AddTexWindow(ctex, curslot_ceil);
    }
#if defined(EXPERIMENT) && EXPERIMENT == 3
    skyceil = 0;
#endif
    if (doceil && skyceil) {
        R_DrawSkyCeiling(poly, n, ss, ceilh - vz16);
    }
}

/* ------------------------------------------------------------------ sprites */
static void R_ProjectSprite(mobj_t *mo, int slot)
{
    spritedef_t *sprdef;
    spriteframe_t *sprframe;
    const dsprrec_t *rec;
    psxsprite_t *vis;
    int tx, tz, rot, lump, flip, x1, x2, y1, y2, left, top, bottom;
    angle_t ang;

    if (mo == viewmobj || (unsigned)mo->sprite >= (unsigned)numsprites) {
        return;
    }
    R_Transform(mo->x >> 12, mo->y >> 12, &tx, &tz);
    if (tz < ZNEAR * 2) {
        return;
    }
    if (tx > tz * 2 || -tx > tz * 2) {
        return;
    }
    sprdef = &sprites[mo->sprite];
    if ((mo->frame & FF_FRAMEMASK) >= sprdef->numframes) {
        return;
    }
    sprframe = &sprdef->spriteframes[mo->frame & FF_FRAMEMASK];
    if (sprframe->rotate) {
        ang = R_PointToAngle2(vx16 << 12, vy16 << 12, mo->x, mo->y);
        rot = (ang - mo->angle + (unsigned)(ANG45 / 2) * 9) >> 29;
    } else {
        rot = 0;
    }
    lump = sprframe->lump[rot];
    flip = (sprframe->flipmask >> rot) & 1;
    if (lump < 0) {
        return;
    }
    rec = (const dsprrec_t *)R_SpriteRecord(lump);
    if (!rec) {
        return;
    }
    left = tx - (rec->leftoffset << 4);
    x1 = CENTERX + (left * FOCALX) / tz;
    x2 = CENTERX + ((left + (rec->fullwidth << 4)) * FOCALX) / tz;
    if (x2 <= 0 || x1 >= SCREENW || x2 <= x1) {
        return;
    }
    top = (mo->z >> 12) + (rec->topoffset << 4) - vz16;
    bottom = top - (rec->fullheight << 4);
    y1 = CENTERY - (top * FOCALY) / tz;
    y2 = CENTERY - (bottom * FOCALY) / tz;
    if (y2 <= 0 || y1 >= VIEWH || y2 <= y1) {
        return;
    }
    if (numvissprites >= MAXVISSPRITES) {
        return;
    }
    vis = &psxsprites[numvissprites++];
    vis->slot = slot;
    vis->z = tz;
    vis->x1 = x1;
    vis->x2 = x2;
    vis->y1 = y1;
    vis->y2 = y2;
    vis->lump = lump;
    vis->flip = flip;
    vis->mode = (mo->flags & MF_SHADOW) ? 1 : 0;
    vis->rec = (const unsigned char *)rec;
    if ((mo->frame & FF_FULLBRIGHT) || r_fixedmap) {
        vis->color = 128;
    } else {
        vis->color = R_Light(R_StartMap(mo->subsector->sector->lightlevel, 0), tz);
    }
}

static void R_AddPSprite(pspdef_t *psp, int light, int layer, int shadow)
{
    spritedef_t *sprdef;
    spriteframe_t *sprframe;
    const dsprrec_t *rec;
    psxsprite_t *vis;
    int lump, x1, y1;
    state_t *st = psp->state;

    if (!st || (unsigned)st->sprite >= (unsigned)numsprites) {
        return;
    }
    sprdef = &sprites[st->sprite];
    if ((st->frame & FF_FRAMEMASK) >= sprdef->numframes) {
        return;
    }
    sprframe = &sprdef->spriteframes[st->frame & FF_FRAMEMASK];
    lump = sprframe->lump[0];
    if (lump < 0 || numvissprites >= MAXVISSPRITES) {
        return;
    }
    rec = (const dsprrec_t *)R_SpriteRecord(lump);
    if (!rec) {
        return;
    }
    /* Doom psprite placement (320x168 view), stretched to the 208 line view */
    x1 = (psp->sx >> FRACBITS) - rec->leftoffset;
    y1 = (psp->sy >> FRACBITS) - rec->topoffset - 16;
    vis = &psxsprites[numvissprites++];
    vis->slot = OT_PSPRITE;
    vis->z = 1 - layer;
    vis->x1 = x1;
    vis->x2 = x1 + rec->fullwidth;
    vis->y1 = (y1 * VIEWH) / 168;
    vis->y2 = ((y1 + rec->fullheight) * VIEWH) / 168;
    vis->lump = lump;
    vis->flip = (sprframe->flipmask & 1);
    vis->rec = (const unsigned char *)rec;
    vis->mode = shadow;
    vis->color = ((st->frame & FF_FULLBRIGHT) || r_fixedmap) ? 128 : light;
}

static void R_EmitSprite(psxsprite_t *vis)
{
    const dsprrec_t *rec = (const dsprrec_t *)vis->rec;
    POLY_FT4 *p;
    int u0, v0, tpage, x1 = vis->x1, x2 = vis->x2, y1 = vis->y1, y2 = vis->y2;
    int ul, ur, vt, vb, w, h;

    if (!rec || !SC_Cache(vis->lump, vis->rec, &u0, &v0, &tpage)) {
        return;
    }
    w = rec->width;
    h = rec->height;
    if (vis->flip) {
        ul = u0 + w - 1;
        ur = u0 - 1;
    } else {
        ul = u0;
        ur = u0 + w;
    }
    vt = v0;
    vb = v0 + h;
    if (x2 - x1 > 600 || y2 - y1 > 400 || x1 < -300 || y1 < -300) {
        int nx1 = x1 < 0 ? 0 : x1, nx2 = x2 > SCREENW ? SCREENW : x2;
        int ny1 = y1 < 0 ? 0 : y1, ny2 = y2 > VIEWH ? VIEWH : y2;
        int nul, nur, nvt, nvb;
        nul = ul + ((ur - ul) * (nx1 - x1)) / (x2 - x1);
        nur = ul + ((ur - ul) * (nx2 - x1)) / (x2 - x1);
        nvt = vt + ((vb - vt) * (ny1 - y1)) / (y2 - y1);
        nvb = vt + ((vb - vt) * (ny2 - y1)) / (y2 - y1);
        x1 = nx1;
        x2 = nx2;
        y1 = ny1;
        y2 = ny2;
        ul = nul;
        ur = nur;
        vt = nvt;
        vb = nvb;
        if (x2 <= x1 || y2 <= y1) {
            return;
        }
    }
    p = (POLY_FT4 *)R_AllocPrim(sizeof(POLY_FT4));
    if (!p) {
        return;
    }
    setPolyFT4(p);
    setXY4(p, x1, y1, x2, y1, x1, y2, x2, y2);
    setUV4(p, ClampUV(ul), vt, ClampUV(ur), vt, ClampUV(ul), ClampUV(vb), ClampUV(ur), ClampUV(vb));
    if (vis->mode) {
        /* spectres and invisibility: darken what is behind (subtractive) */
        setRGB0(p, 40, 40, 40);
        setSemiTrans(p, 1);
        p->tpage = tpage | (2 << 5);
    } else {
        setRGB0(p, vis->color, vis->color, vis->color);
        p->tpage = tpage;
    }
    p->clut = main_clut;
    addPrim(ot + vis->slot, p);
    r_stats_sprites++;
}

static void R_DrawVisSprites(void)
{
    int i, j;
    psxsprite_t *tmp;

    for (i = 0; i < numvissprites; i++) {
        vissorted[i] = &psxsprites[i];
    }
    /* nearest first: primitives are prepended, so the farthest one is drawn first */
    for (i = 1; i < numvissprites; i++) {
        tmp = vissorted[i];
        j = i - 1;
        while (j >= 0 && vissorted[j]->z > tmp->z) {
            vissorted[j + 1] = vissorted[j];
            j--;
        }
        vissorted[j + 1] = tmp;
    }
    /* the weapon first: in the sprite cache it may take the place of anything not drawn yet */
    for (i = 0; i < numvissprites; i++) {
        if (vissorted[i]->slot == OT_PSPRITE) {
            SC_Touch(vissorted[i]->lump);
        }
    }
    for (i = 0; i < numvissprites; i++) {
        if (vissorted[i]->slot == OT_PSPRITE) {
            R_EmitSprite(vissorted[i]);
        }
    }
    /* then the things: all of them stay in the cache while their new pictures are placed */
    for (i = 0; i < numvissprites; i++) {
        if (vissorted[i]->slot != OT_PSPRITE) {
            SC_Touch(vissorted[i]->lump);
        }
    }
    for (i = 0; i < numvissprites; i++) {
        if (vissorted[i]->slot != OT_PSPRITE) {
            R_EmitSprite(vissorted[i]);
        }
    }
}

/* things of every sector we saw, each in the sprite slot of its own subsector */
static void R_AddVisSectorSprites(void)
{
    int i, ss, stamp;
    mobj_t *mo;
    for (i = 0; i < numvissectors; i++) {
        for (mo = vissectors[i]->thinglist; mo; mo = mo->snext) {
            ss = mo->subsector - subsectors;
            if (ss < 0 || ss >= numpolyss) {
                continue;
            }
            stamp = ssstamp[ss];
            if ((stamp >> 12) != stampbase) {
                continue;
            }
            R_ProjectSprite(mo, OT_WORLD + 4 * (stamp & 0xfff));
        }
    }
}

/* ------------------------------------------------------------------ BSP */
static void R_Subsector(int num)
{
    subsector_t *sub = &subsectors[num];
    sector_t *sec = sub->sector;
    int i;

    if (visitcount >= MAXVISSUB) {
        return;
    }
    curslot = OT_WORLD + 4 * visitcount + 1;
    curslot_ceil = curslot + 1;
    curslot_floor = curslot + 2;
    if (num < numpolyss) {
        ssstamp[num] = (stampbase << 12) | visitcount;
    }
    visitcount++;
    r_stats_subsectors++;
    RDEBUG(("ss %d sector %d fl %d ce %d solid %d\n", num, (int)(sec - sectors), sec->floorheight >> 16,
            sec->ceilingheight >> 16, solidcount));
    if (sec->validcount != validcount) {
        sec->validcount = validcount;
        if (numvissectors < MAXVISSECTORS) {
            vissectors[numvissectors++] = sec;
        }
    }
    if (num < numpolyss) {
        short *b = &ssbox[4 * num];
        int t0 = GPU_Clock(), vis;
        {
            FT_START(tb);
            vis = R_CheckBBoxMap(b[BOXTOP], b[BOXBOTTOM], b[BOXLEFT], b[BOXRIGHT]);
            FT_END(tb, r_ft_bbox);
        }
        RDEBUG(("  bbox %d %d %d %d vis %d\n", b[BOXTOP], b[BOXBOTTOM], b[BOXLEFT], b[BOXRIGHT], vis));
        if (vis) {
            FT_START(tf);
            R_DrawFlats(sub, num);
            FT_END(tf, r_ft_setup);
        }
        r_time_flats += (GPU_Clock() - t0) & 0xffff;
    }
    {
        int t0 = GPU_Clock();
        for (i = 0; i < sub->numlines; i++) {
            R_AddSeg(sub->firstline + i);
        }
        r_time_segs += (GPU_Clock() - t0) & 0xffff;
    }
}

void R_RenderBSPNode(int bspnum)
{
    node_t *bsp;
    int side;

    while (!(bspnum & NF_SUBSECTOR)) {
        if (solidcount >= SCREENW) {
            return;
        }
        bsp = &nodes[bspnum];
        side = R_PointOnSide(vx16 << 12, vy16 << 12, bsp);
        R_RenderBSPNode(bsp->children[side]);
        if (!R_CheckBBox(bsp->bbox[side ^ 1])) {
            return;
        }
        bspnum = bsp->children[side ^ 1];
    }
    if (solidcount >= SCREENW) {
        return;
    }
    R_Subsector(bspnum & ~NF_SUBSECTOR);
}

int R_WeaponLight(int lightlevel)
{
    return R_Light(R_StartMap(lightlevel, 0), 16);
}

void R_RenderPlayerView(player_t *player)
{
    int i, fine, light, shadow;
    mobj_t *mo = player->mo;

    numvissprites = 0;
    r_stats_polys = 0;
    r_stats_subsectors = 0;
    r_stats_sprites = 0;
    if (!mo || !ltex) {
        return;
    }
    viewplayer = player;
    viewmobj = mo;
    vx16 = mo->x >> 12;
    vy16 = mo->y >> 12;
    vz16 = player->viewz >> 12;
    fine = mo->angle >> ANGLETOFINESHIFT;
    vsin = finesine[fine] >> 4;
    vcos = finecosine[fine] >> 4;
    skyu16 = (mo->angle >> 18) & 0xfff;
    r_extralight = player->extralight;
    r_fixedmap = player->fixedcolormap;

    memset(solidcol, 0, SCREENW);
    solidcount = 0;
    visitcount = 0;
    numvissectors = 0;
    skydrawn = 0;
    stampbase = (stampbase + 1) & 0xfffff;
    if (!stampbase) {
        stampbase = 1;
    }
    R_SetupGTE();
    validcount++;
    {
        int t0 = GPU_Clock();
        R_RenderBSPNode(numnodes - 1);
        r_time_bsp += (GPU_Clock() - t0) & 0xffff;
    }
    if (skydrawn) {
        spt_t bg[4];
        bg[0].x = 0;
        bg[0].y = 0;
        bg[1].x = SCREENW;
        bg[1].y = 0;
        bg[2].x = SCREENW;
        bg[2].y = VIEWH;
        bg[3].x = 0;
        bg[3].y = VIEWH;
        curslot = OTLEN - 1;
        R_SkyScreenPoly(bg, 4, 0, SCREENW);
    }
    R_AddVisSectorSprites();

    /* weapon */
    light = R_WeaponLight(mo->subsector->sector->lightlevel);
    shadow = (player->powers[pw_invisibility] > 4 * 32 || (player->powers[pw_invisibility] & 8)) ? 1 : 0;
    for (i = 0; i < NUMPSPRITES; i++) {
        if (player->psprites[i].state) {
            R_AddPSprite(&player->psprites[i], light, i, shadow);
        }
    }
    {
        int t0 = GPU_Clock();
        R_DrawVisSprites();
        r_time_sprites += (GPU_Clock() - t0) & 0xffff;
    }
}
