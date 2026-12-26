/* v_video.c - id's 2D drawing API on the GPU.
 *
 * Doom draws its UI in 320x200 coordinates; the PlayStation screen is 320x240. Pictures are
 * stretched by 6/5 vertically, except the status bar (y >= 168 while v_statusbar is set), which is
 * drawn unscaled below the 208 line 3D view. Every call adds primitives to the UI chain, which is
 * drawn in call order on top of the 3D view. A patch_t pointer is a uipic_t from a UIDIR.
 */
#include "doomdef.h"
#include "doomstat.h"
#include "i_system.h"
#include "z_zone.h"
#include "w_wad.h"
#include "r_local.h"
#include "v_video.h"
#include "psx.h"
#include "st_stuff.h"

byte *screens[5];
int dirtybox[4];
int usegamma;
int v_statusbar;

byte gammatable[5][256];

static duientry_t *common_ui;
static int common_ui_count;
static unsigned char *common_uidata;

void V_Init(void)
{
    long *p = (long *)W_PackEntry(PACK_COMMON, "UIDIR", NULL);
    common_ui_count = p ? p[0] : 0;
    common_ui = p ? (duientry_t *)(p + 1) : NULL;
    common_uidata = (unsigned char *)W_PackEntry(PACK_COMMON, "UIDATA", NULL);
}

int V_ScaleY(int y)
{
    return (y * 6 + 2) / 5;
}

static void V_MapY(int y, int h, int *y1, int *y2)
{
    if (v_statusbar && y >= ST_Y) {
        *y1 = SBARY + (y - ST_Y);
        *y2 = *y1 + h;
    } else {
        *y1 = V_ScaleY(y);
        *y2 = V_ScaleY(y + h);
    }
}

static void V_Quad(int x1, int y1, int x2, int y2, int u0, int v0, int u1, int v1, int tpage, int clut, int color,
                   int semi)
{
    POLY_FT4 *p = (POLY_FT4 *)R_AllocPrim(sizeof(POLY_FT4));
    if (!p) {
        return;
    }
    if (u0 < 0) {
        u0 = 0;
    }
    if (u1 > 255) {
        u1 = 255;
    }
    if (u0 > 255) {
        u0 = 255;
    }
    if (u1 < 0) {
        u1 = 0;
    }
    if (v1 > 255) {
        v1 = 255;
    }
    setPolyFT4(p);
    setXY4(p, x1, y1, x2, y1, x1, y2, x2, y2);
    setUV4(p, u0, v0, u1, v0, u0, v1, u1, v1);
    if (color < 0) {
        setRGB0(p, 128, 128, 128);
        setShadeTex(p, 1);
    } else {
        setRGB0(p, color, color, color);
    }
    if (semi) {
        setSemiTrans(p, 1);
    }
    p->tpage = tpage;
    p->clut = clut;
    R_AddUI(p);
}

/* draw a UI picture at screen coordinates with the given screen size */
void V_DrawPicXY(const uipic_t *pic, int x, int y, int w, int h, int color, int flip)
{
    int k;
    if (!pic || pic->width <= 0 || pic->height <= 0) {
        return;
    }
    if (pic->flags & UF_RAM) {
        int u, v, tpage, key;
        const unsigned char *rec;
        if (!common_ui || !common_uidata) {
            return;
        }
        key = SC_UIKEY + (int)(((const duientry_t *)((const char *)pic - 8)) - common_ui);
        rec = common_uidata + pic->dataofs;
        if (!SC_Cache(key, rec, &u, &v, &tpage)) {
            return;
        }
        if (flip) {
            V_Quad(x, y, x + w, y + h, u + pic->width - 1, v, u - 1, v + pic->height, tpage, main_clut, color, 0);
        } else {
            V_Quad(x, y, x + w, y + h, u, v, u + pic->width, v + pic->height, tpage, main_clut, color, 0);
        }
        return;
    }
    for (k = 0; k < pic->numparts; k++) {
        const uipart_t *pt = &pic->part[k];
        int px1, px2;
        if (flip) {
            px1 = x + ((pic->width - pt->x - pt->w) * w) / pic->width;
            px2 = x + ((pic->width - pt->x) * w) / pic->width;
            V_Quad(px1, y, px2, y + h, pt->u + pt->w - 1, pt->v, pt->u - 1, pt->v + pic->height,
                   pt->tpage, pt->clut, color, 0);
        } else {
            px1 = x + (pt->x * w) / pic->width;
            px2 = x + ((pt->x + pt->w) * w) / pic->width;
            V_Quad(px1, y, px2, y + h, pt->u, pt->v, pt->u + pt->w, pt->v + pic->height, pt->tpage, pt->clut, color, 0);
        }
    }
}

static void V_DrawPatchMode(int x, int y, patch_t *patch, int flip)
{
    const uipic_t *pic = (const uipic_t *)patch;
    int y1, y2;
    if (!pic) {
        return;
    }
    if (flip) {
        x -= pic->width - 1 - pic->leftoffset;
    } else {
        x -= pic->leftoffset;
    }
    y -= pic->topoffset;
    V_MapY(y, pic->height, &y1, &y2);
    V_DrawPicXY(pic, x, y1, pic->width, y2 - y1, -1, flip);
}

void V_DrawPatch(int x, int y, int scrn, patch_t *patch)
{
    V_DrawPatchMode(x, y, patch, 0);
}

void V_DrawPatchDirect(int x, int y, int scrn, patch_t *patch)
{
    V_DrawPatchMode(x, y, patch, 0);
}

void V_DrawPatchFlipped(int x, int y, int scrn, patch_t *patch)
{
    V_DrawPatchMode(x, y, patch, 1);
}

/* a sprite lump (finale cast), Doom coordinates */
void V_DrawSpriteLump(int x, int y, int lump, int flip)
{
    const unsigned char *rec;
    const dsprrec_t *r;
    int u, v, tpage, x1, y1, y2;

    if (lump < 0 || lump >= numspritelumps_global) {
        return;
    }
    rec = R_SpriteRecord(lump);
    if (!rec || !SC_Cache(lump, rec, &u, &v, &tpage)) {
        return;
    }
    r = (const dsprrec_t *)rec;
    if (flip) {
        x1 = x - (r->fullwidth - 1 - r->leftoffset);
    } else {
        x1 = x - r->leftoffset;
    }
    y1 = V_ScaleY(y - r->topoffset);
    y2 = V_ScaleY(y - r->topoffset + r->fullheight);
    if (flip) {
        V_Quad(x1, y1, x1 + r->fullwidth, y2, u + r->width - 1, v, u - 1, v + r->height, tpage, main_clut, -1, 0);
    } else {
        V_Quad(x1, y1, x1 + r->fullwidth, y2, u, v, u + r->width, v + r->height, tpage, main_clut, -1, 0);
    }
}

/* the background of the finale text screens: a 64x64 flat repeated over the screen */
void V_DrawFlatTiled(const char *name)
{
    const uipic_t *pic;
    int lump = W_CheckNumForName((char *)name), x, y;
    if (lump < 0) {
        V_FillRect(0, 0, SCREENW, SCREENH, 0, 0, 0);
        return;
    }
    pic = (const uipic_t *)W_CacheLumpNum(lump, PU_CACHE);
    for (y = 0; y < 200; y += 64) {
        int y1 = V_ScaleY(y), y2 = V_ScaleY(y + 64);
        for (x = 0; x < 320; x += 64) {
            V_DrawPicXY(pic, x, y1, 64, y2 - y1, -1, 0);
        }
    }
}

void V_FillRect(int x, int y, int w, int h, int r, int g, int b)
{
    TILE *t = (TILE *)R_AllocPrim(sizeof(TILE));
    if (!t) {
        return;
    }
    setTile(t);
    setXY0(t, x, y);
    setWH(t, w, h);
    setRGB0(t, r, g, b);
    R_AddUI(t);
}

/* semi-transparent rectangle; mode: 0 = 50% blend, 1 = add, 2 = subtract, 3 = add 25% */
void V_Shade(int x, int y, int w, int h, int r, int g, int b, int mode)
{
    DR_TPAGE *tp = (DR_TPAGE *)R_AllocPrim(sizeof(DR_TPAGE));
    TILE *t = (TILE *)R_AllocPrim(sizeof(TILE));
    if (!tp || !t) {
        return;
    }
    setDrawTPage(tp, 0, 1, getTPage(0, mode, 0, 0));
    R_AddUI(tp);
    setTile(t);
    setXY0(t, x, y);
    setWH(t, w, h);
    setRGB0(t, r, g, b);
    setSemiTrans(t, 1);
    R_AddUI(t);
}

/* automap: lines in Doom's 320x168 view coordinates, colours are palette indices */
static const byte *V_Palette(void)
{
    static const byte *pal;
    if (!pal) {
        int lump = W_CheckNumForName("PLAYPAL");
        pal = lump >= 0 ? (const byte *)W_CacheLumpNum(lump, PU_STATIC) : NULL;
    }
    return pal;
}

void V_AutomapFill(int color)
{
    const byte *pal = V_Palette();
    if (pal) {
        V_FillRect(0, 0, SCREENW, VIEWH, pal[3 * color], pal[3 * color + 1], pal[3 * color + 2]);
    }
}

void V_AutomapLine(int x1, int y1, int x2, int y2, int color)
{
    const byte *pal = V_Palette();
    LINE_F2 *l;
    if (!pal) {
        return;
    }
    l = (LINE_F2 *)R_AllocPrim(sizeof(LINE_F2));
    if (!l) {
        return;
    }
    setLineF2(l);
    setXY2(l, x1, (y1 * VIEWH) / 168, x2, (y2 * VIEWH) / 168);
    setRGB0(l, pal[3 * color], pal[3 * color + 1], pal[3 * color + 2]);
    R_AddUI(l);
}

void V_CopyRect(int srcx, int srcy, int srcscrn, int width, int height, int destx, int desty, int destscrn)
{
}

void V_DrawBlock(int x, int y, int scrn, int width, int height, byte *src)
{
}

void V_GetBlock(int x, int y, int scrn, int width, int height, byte *dest)
{
}

void V_MarkRect(int x, int y, int width, int height)
{
}
