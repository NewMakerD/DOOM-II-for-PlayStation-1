/* r_data.c - texture, flat and sprite tables and the geometry helpers the game code shares with the
 * renderer. R_PointOnSide, R_PointToAngle(2), R_PointToDist and R_PointInSubsector are id's code
 * unchanged (demo playback depends on them being bit exact).
 */
#include "doomdef.h"
#include "doomstat.h"
#include "i_system.h"
#include "z_zone.h"
#include "w_wad.h"
#include "m_bbox.h"
#include "r_local.h"
#include "r_sky.h"
#include "psx.h"

int validcount = 1;
fixed_t *finecosine = &finesine[FINEANGLES / 4];

fixed_t viewx, viewy, viewz;
angle_t viewangle;
player_t *viewplayer;
int viewwidth = 320, scaledviewwidth = 320, viewheight = 168;
int viewwindowx, viewwindowy;
int detailshift;
boolean setsizeneeded;
lighttable_t *fixedcolormap;
int extralight;
lighttable_t *colormaps;

int numtextures;
fixed_t *textureheight;
int *texturetranslation;
int firstflat;
int numflats;
int *flattranslation;
int firstspritelump, lastspritelump, numspritelumps;
fixed_t *spritewidth, *spriteoffset, *spritetopoffset;

int numsprites;
spritedef_t *sprites;

static dtexname_t *texnames;
static char *flatnames;

dsprlump_t *sprlumpinfo;
int numspritelumps_global;

void R_InitData(void)
{
    int i, size;
    long *p;
    dsprinfo_t *si;
    dsprdef_t *defs;
    spriteframe_t *frames;

    p = (long *)W_PackEntry(PACK_COMMON, "TEXNAMES", &size);
    numtextures = p[0];
    texnames = (dtexname_t *)(p + 1);
    textureheight = Z_Malloc(numtextures * sizeof(fixed_t), PU_STATIC, NULL);
    texturetranslation = Z_Malloc((numtextures + 1) * sizeof(int), PU_STATIC, NULL);
    for (i = 0; i < numtextures; i++) {
        textureheight[i] = texnames[i].height << FRACBITS;
        texturetranslation[i] = i;
    }
    texturetranslation[numtextures] = numtextures;

    p = (long *)W_PackEntry(PACK_COMMON, "FLATNAME", &size);
    numflats = p[0];
    flatnames = (char *)(p + 1);
    firstflat = 0;
    flattranslation = Z_Malloc((numflats + 1) * sizeof(int), PU_STATIC, NULL);
    for (i = 0; i <= numflats; i++) {
        flattranslation[i] = i;
    }

    si = (dsprinfo_t *)W_PackEntry(PACK_COMMON, "SPRINFO", &size);
    defs = (dsprdef_t *)(si + 1);
    frames = (spriteframe_t *)(defs + si->numsprites);
    sprlumpinfo = (dsprlump_t *)(frames + si->numframes);
    numspritelumps_global = si->numlumps;
    numspritelumps = si->numlumps;
    firstspritelump = 0;
    lastspritelump = si->numlumps - 1;
    numsprites = si->numsprites;
    sprites = Z_Malloc(numsprites * sizeof(spritedef_t), PU_STATIC, NULL);
    for (i = 0; i < numsprites; i++) {
        sprites[i].numframes = defs[i].numframes;
        sprites[i].spriteframes = frames + defs[i].firstframe;
    }
}

void R_Init(void)
{
    R_InitData();
    R_InitSkyMap();
}

static int Name8Equal(const char *a, const char *b)
{
    return !strncasecmp(a, b, 8);
}

int R_CheckTextureNumForName(char *name)
{
    int i;
    if (name[0] == '-') {
        return 0;
    }
    for (i = 0; i < numtextures; i++) {
        if (Name8Equal(texnames[i].name, name)) {
            return i;
        }
    }
    return -1;
}

int R_TextureNumForName(char *name)
{
    int i = R_CheckTextureNumForName(name);
    if (i == -1) {
        I_Error("R_TextureNumForName: %.8s not found", name);
    }
    return i;
}

int R_CheckFlatNumForName(char *name)
{
    int i;
    for (i = numflats - 1; i >= 0; i--) {
        if (Name8Equal(flatnames + 8 * i, name)) {
            return i;
        }
    }
    return -1;
}

int R_FlatNumForName(char *name)
{
    int i = R_CheckFlatNumForName(name);
    if (i == -1) {
        I_Error("R_FlatNumForName: %.8s not found", name);
    }
    return i;
}

void R_PrecacheLevel(void)
{
}

void R_InitSprites(char **namelist)
{
}

void R_SetViewSize(int blocks, int detail)
{
}

void R_ExecuteSetViewSize(void)
{
    setsizeneeded = false;
}

void R_FillBackScreen(void)
{
}

void R_DrawViewBorder(void)
{
}

void R_VideoErase(unsigned ofs, int count)
{
}

/* ------------------------------------------------------------------ id geometry helpers */
int R_PointOnSide(fixed_t x, fixed_t y, node_t *node)
{
    fixed_t dx, dy, left, right;

    if (!node->dx) {
        if (x <= node->x) {
            return node->dy > 0;
        }
        return node->dy < 0;
    }
    if (!node->dy) {
        if (y <= node->y) {
            return node->dx < 0;
        }
        return node->dx > 0;
    }
    dx = (x - node->x);
    dy = (y - node->y);
    if ((node->dy ^ node->dx ^ dx ^ dy) & 0x80000000) {
        if ((node->dy ^ dx) & 0x80000000) {
            return 1;
        }
        return 0;
    }
    left = FixedMul(node->dy >> FRACBITS, dx);
    right = FixedMul(dy, node->dx >> FRACBITS);
    if (right < left) {
        return 0;
    }
    return 1;
}

int R_PointOnSegSide(fixed_t x, fixed_t y, seg_t *line)
{
    fixed_t lx, ly, ldx, ldy, dx, dy, left, right;

    lx = line->v1->x;
    ly = line->v1->y;
    ldx = line->v2->x - lx;
    ldy = line->v2->y - ly;
    if (!ldx) {
        if (x <= lx) {
            return ldy > 0;
        }
        return ldy < 0;
    }
    if (!ldy) {
        if (y <= ly) {
            return ldx < 0;
        }
        return ldx > 0;
    }
    dx = (x - lx);
    dy = (y - ly);
    if ((ldy ^ ldx ^ dx ^ dy) & 0x80000000) {
        if ((ldy ^ dx) & 0x80000000) {
            return 1;
        }
        return 0;
    }
    left = FixedMul(ldy >> FRACBITS, dx);
    right = FixedMul(dy, ldx >> FRACBITS);
    if (right < left) {
        return 0;
    }
    return 1;
}

angle_t R_PointToAngle(fixed_t x, fixed_t y)
{
    x -= viewx;
    y -= viewy;
    if ((!x) && (!y)) {
        return 0;
    }
    if (x >= 0) {
        if (y >= 0) {
            if (x > y) {
                return tantoangle[SlopeDiv(y, x)];
            } else {
                return ANG90 - 1 - tantoangle[SlopeDiv(x, y)];
            }
        } else {
            y = -y;
            if (x > y) {
                return -tantoangle[SlopeDiv(y, x)];
            } else {
                return ANG270 + tantoangle[SlopeDiv(x, y)];
            }
        }
    } else {
        x = -x;
        if (y >= 0) {
            if (x > y) {
                return ANG180 - 1 - tantoangle[SlopeDiv(y, x)];
            } else {
                return ANG90 + tantoangle[SlopeDiv(x, y)];
            }
        } else {
            y = -y;
            if (x > y) {
                return ANG180 + tantoangle[SlopeDiv(y, x)];
            } else {
                return ANG270 - 1 - tantoangle[SlopeDiv(x, y)];
            }
        }
    }
    return 0;
}

angle_t R_PointToAngle2(fixed_t x1, fixed_t y1, fixed_t x2, fixed_t y2)
{
    viewx = x1;
    viewy = y1;
    return R_PointToAngle(x2, y2);
}

fixed_t R_PointToDist(fixed_t x, fixed_t y)
{
    int angle;
    fixed_t dx, dy, temp, dist;

    dx = abs(x - viewx);
    dy = abs(y - viewy);
    if (dy > dx) {
        temp = dx;
        dx = dy;
        dy = temp;
    }
    angle = (tantoangle[FixedDiv(dy, dx) >> DBITS] + ANG90) >> ANGLETOFINESHIFT;
    dist = FixedDiv(dx, finesine[angle]);
    return dist;
}

subsector_t *R_PointInSubsector(fixed_t x, fixed_t y)
{
    node_t *node;
    int side, nodenum;

    if (!numnodes) {
        return subsectors;
    }
    nodenum = numnodes - 1;
    while (!(nodenum & NF_SUBSECTOR)) {
        node = &nodes[nodenum];
        side = R_PointOnSide(x, y, node);
        nodenum = node->children[side];
    }
    return &subsectors[nodenum & ~NF_SUBSECTOR];
}
