/* i_gpu.c - display buffers, ordering tables, primitive memory and the VRAM sprite cache */
#include "doomdef.h"
#include "i_system.h"
#include "psx.h"
#include <libapi.h>

typedef struct {
    DRAWENV draw;
    DISPENV disp;
    u_long ot[OTLEN];
    unsigned char *prim;
} dbuf_t;

static dbuf_t dbuf[2];
/* both primitive buffers in one block: lent to the memory card code between frames */
static u_long primmem[2 * PRIMBUF_SIZE / 4];
static int curbuf;
static unsigned char *nextprim;
static unsigned char *primend;
u_long *ot;
int framecount;
int r_pal;
int r_vsyncrate = 60;
unsigned short main_clut;
int gpu_time_wait, gpu_time_upload;

/* UI chain: primitives appended in drawing order, spliced into OT slot 0 at the end of the frame */
static u_long *ui_head;
static u_long *ui_tail;

int GPU_Fine(void)
{
    return GetRCnt(RCntCNT2) & 0xffff;
}

int GPU_Clock(void)
{
    return GetRCnt(RCntCNT1) & 0xffff;
}

void *R_AllocPrim(int size)
{
    unsigned char *p = nextprim;
    if (p + size > primend) {
        return NULL;
    }
    nextprim += size;
    return p;
}

void R_AddUI(void *prim)
{
    u_long *p = (u_long *)prim;
    setaddr(p, 0xffffff);
    if (ui_tail) {
        setaddr(ui_tail, p);
    } else {
        ui_head = p;
    }
    ui_tail = p;
}

void GPU_Init(void)
{
    int i;

    /* the BIOS version string ends with 'E' on European (PAL) consoles */
    r_pal = (*(volatile char *)0xBFC7FF52 == 'E');
    r_vsyncrate = r_pal ? 50 : 60;
    SetVideoMode(r_pal ? MODE_PAL : MODE_NTSC);
    ResetGraph(0);
    SetGraphDebug(0);
    SetRCnt(RCntCNT1, 0xffff, RCntMdNOINTR);
    StartRCnt(RCntCNT1);
    SetRCnt(RCntCNT2, 0xffff, RCntMdNOINTR);
    StartRCnt(RCntCNT2);
    dbuf[0].prim = (unsigned char *)primmem;
    dbuf[1].prim = (unsigned char *)primmem + PRIMBUF_SIZE;
    SetDefDrawEnv(&dbuf[0].draw, 0, 0, SCREENW, SCREENH);
    SetDefDispEnv(&dbuf[0].disp, 0, 240, SCREENW, SCREENH);
    SetDefDrawEnv(&dbuf[1].draw, 0, 240, SCREENW, SCREENH);
    SetDefDispEnv(&dbuf[1].disp, 0, 0, SCREENW, SCREENH);
    for (i = 0; i < 2; i++) {
        dbuf[i].draw.isbg = 1;
        dbuf[i].draw.dtd = 1;
        setRGB0(&dbuf[i].draw, 0, 0, 0);
        if (r_pal) {
            dbuf[i].disp.screen.y = 24;
            dbuf[i].disp.screen.h = 240;
        }
    }
    main_clut = getClut(320, 511);
    curbuf = 0;
    {
        RECT r;
        setRECT(&r, 0, 0, 320, 480);
        ClearImage(&r, 0, 0, 0);
        DrawSync(0);
    }
    PutDrawEnv(&dbuf[0].draw);
    PutDispEnv(&dbuf[0].disp);
    SetDispMask(1);
    GPU_DefaultCache();
    GPU_BeginFrame();
}

static void SC_BeginFrame(void);

void GPU_BeginFrame(void)
{
    dbuf_t *db = &dbuf[curbuf];
    SC_BeginFrame();
    ClearOTagR(db->ot, OTLEN);
    ot = db->ot;
    nextprim = db->prim;
    primend = db->prim + PRIMBUF_SIZE;
    ui_head = ui_tail = NULL;
}

/* Lend both primitive buffers (200 KB) to code that runs between two frames, such as saving
 * and loading games. The frame being built must still be empty; the next frame rebuilds it. */
unsigned char *GPU_BorrowMemory(int *size)
{
    DrawSync(0);
    *size = 2 * PRIMBUF_SIZE;
    return (unsigned char *)primmem;
}

/* ------------------------------------------------------------------ sprite cache */
/* Pictures (sprites, menu graphics) are packed on shelves - rows of pictures of about the same height -
 * in 8-bit pages of 256x256 texels. Every picture remembers the last frame it was used in. When a new
 * one does not fit, the pictures that were used least recently make room for it, one by one (or whole
 * shelves for a picture of another height). A picture already used in the frame being built always
 * stays: its primitives point at its texels, and the GPU draws them after the uploads at the end of
 * the frame. */
#define SC_MAXSHELVES 32
#define SC_PAGESLOTS 128
#define SC_ARENA (40 * 1024)
#define SC_MAXUPLOADS 128

typedef struct {
    short key;                  /* scentries index; -1: free record */
    unsigned char u, v;         /* top left texel of the area (the picture starts at u + 1) */
    unsigned char w2;           /* area width / 2: the picture and a free column on each side */
    unsigned char h1;           /* area height - 1: the picture and a free row below it */
    unsigned short last;        /* the last frame it was used in (low 16 bits of framecount) */
    int readyframe;             /* first frame the picture may be drawn (upload mode 1) */
} scslot_t;

typedef struct {
    int x, y;                   /* VRAM position (words) */
    int numshelves;             /* the shelves cover rows 0..top-1 in order, the rows below are free */
    int top;
    short shelf_y[SC_MAXSHELVES], shelf_h[SC_MAXSHELVES];
    int numslots;               /* the records in use are below this index */
    scslot_t slot[SC_PAGESLOTS];
} scpage_t;

typedef struct {
    unsigned char page, slot;   /* valid while that record holds this key */
} scentry_t;

typedef struct {
    const unsigned char *rec;
    short page, slot, u, v, w, h;
    short key;
} scupload_t;

/* How pictures go to VRAM (switched in the game, Select + triangle x4):
 * 0: all new pictures of a frame are uploaded before the frame is drawn
 * 1: one upload per frame right after the vertical blank, a texture cache flush before drawing,
 *    and a picture is first drawn in the frame after its upload (POPS loses transfers that come
 *    while its GPU is still busy) */
int sc_upload_mode;

static scpage_t scpages[SC_MAXPAGES];
int sc_stat_uploads, sc_stat_evictions, sc_stat_badfetch, sc_stat_nospace;  /* automated tests */
static int numscpages;
static scentry_t scentries[SC_MAXKEYS];
static scupload_t scuploads[SC_MAXUPLOADS];
static int numscuploads;
static int sc_repack, sc_lastrepack = -1000;  /* a picture found no room: repack in the next frame */
int sc_stat_repacks;
/* shared scratch memory: sprite decoding at the end of a frame, CD staging while loading */
unsigned char psx_scratch[SC_ARENA];
#define scarena psx_scratch

static void SC_ClearPage(scpage_t *pg)
{
    pg->numshelves = 0;
    pg->top = 0;
    pg->numslots = 0;
}

void GPU_SetCachePages(int count, const unsigned short *xy)
{
    int i;
    if (count > SC_MAXPAGES) {
        count = SC_MAXPAGES;
    }
    numscpages = count;
    for (i = 0; i < count; i++) {
        scpages[i].x = xy[2 * i];
        scpages[i].y = xy[2 * i + 1];
        SC_ClearPage(&scpages[i]);
    }
    for (i = 0; i < SC_MAXKEYS; i++) {
        scentries[i].page = 0xff;
    }
    numscuploads = 0;
}

/* sprite cache pages while no level is loaded (menus, title, finale) */
void GPU_DefaultCache(void)
{
    static const unsigned short pages[4] = {704, 256, 832, 256};
    GPU_SetCachePages(2, pages);
}

void SC_Flush(void)
{
    int i;
    for (i = 0; i < numscpages; i++) {
        SC_ClearPage(&scpages[i]);
    }
}

static scslot_t *SC_Lookup(int key)
{
    const scentry_t *e = &scentries[key];
    scpage_t *pg;
    if (e->page >= numscpages) {
        return NULL;
    }
    pg = &scpages[e->page];
    if (e->slot >= pg->numslots || pg->slot[e->slot].key != key) {
        return NULL;
    }
    return &pg->slot[e->slot];
}

/* Mark a cached picture as used in this frame. The renderer touches all sprites of a frame before it
 * draws the first one, so that new sprites never push out ones that are still to be drawn. */
void SC_Touch(int key)
{
    scslot_t *s;
    if (key >= 0 && key < SC_MAXKEYS && (s = SC_Lookup(key)) != NULL) {
        s->last = (unsigned short)framecount;
    }
}

static void SC_FreeSlot(scpage_t *pg, int i)
{
    pg->slot[i].key = -1;
    while (pg->numslots > 0 && pg->slot[pg->numslots - 1].key < 0) {
        pg->numslots--;
    }
}

/* Frames since a picture was used; 0: it must stay. Menu pictures of the last frame stay too: they are
 * drawn after the 3D view, which places its new sprites first. */
static int SC_Age(const scslot_t *s, int cur)
{
    int age = (cur - s->last) & 0xffff;
    if (age == 1 && s->key >= SC_UIKEY) {
        return 0;
    }
    return age;
}

#define SC_COST_HOLE     0x1ff          /* emptied shelves */
#define SC_COST_NEWSHELF 0x200          /* free rows at the bottom of a page */
#define SC_COST_EVICT    0x40000000UL   /* + how recently the youngest evicted picture was used */
#define SC_COST_SPAN     0x80000000UL   /* fallback: across shelves or in a much taller one */
#define SC_COST_SPANEVICT 0xC0000000UL

static unsigned long SC_EvictCost(unsigned long base, int minage, long area)
{
    area >>= 8;
    return base + ((unsigned long)(0xffff - minage) << 8) + (area > 255 ? 255 : area);
}

/* Find room for an area of w x h texels (w even). Returns 1 with the page and a record whose u, v,
 * w2, h1 are set; the caller fills in the rest. A picture always starts at the top row of a shelf;
 * one placed by the fallback may reach down into the next shelves. */
static int SC_Place(int w, int h, int *outpage, int *outslot)
{
    static unsigned char shelfof[256];          /* shelf index by its first row */
    static unsigned char pinned[SC_MAXSHELVES], count[SC_MAXSHELVES];
    static unsigned short youngest[SC_MAXSHELVES];
    static long shelfarea[SC_MAXSHELVES];
    static unsigned char members[SC_PAGESLOTS];
    unsigned char freerec[SC_MAXPAGES];
    int cur = framecount & 0xffff;
    unsigned long cost, bestcost = 0xffffffffUL;
    int bestpage = -1, bestkind = 0, besta = 0, bestb = 0, bestx = 0;
    int p, s, i, j, k, n, ux, vy, y0, y1;
    scpage_t *pg;
    scslot_t *sl;

    for (p = 0; p < numscpages; p++) {
        pg = &scpages[p];
        freerec[p] = pg->numslots < SC_PAGESLOTS;
        for (s = 0; s < pg->numshelves; s++) {
            shelfof[pg->shelf_y[s]] = s;
            pinned[s] = 0;
            count[s] = 0;
            youngest[s] = 0xffff;
            shelfarea[s] = 0;
        }
        /* what each shelf holds, counting a picture in every shelf it reaches into */
        for (i = 0; i < pg->numslots; i++) {
            int age, bottom;
            long area;
            sl = &pg->slot[i];
            if (sl->key < 0) {
                freerec[p] = 1;
                continue;
            }
            age = SC_Age(sl, cur);
            bottom = sl->v + sl->h1 + 1;
            area = (long)sl->w2 * 2 * (sl->h1 + 1);
            for (s = shelfof[sl->v]; s < pg->numshelves && pg->shelf_y[s] < bottom; s++) {
                if (age == 0) {
                    pinned[s] = 1;
                }
                if (age < youngest[s]) {
                    youngest[s] = age;
                }
                count[s]++;
                shelfarea[s] += area;
            }
        }

        /* a window at the top of a shelf of about the same height: free, or over pictures that were
         * not used in this frame */
        for (s = 0; s < pg->numshelves; s++) {
            int sh = pg->shelf_h[s];
            y0 = pg->shelf_y[s];
            if (sh < h || sh > h + (h >> 1) + 8) {
                continue;
            }
            n = 0;
            if (count[s]) {
                for (i = 0; i < pg->numslots; i++) {
                    sl = &pg->slot[i];
                    if (sl->key >= 0 && sl->v < y0 + sh && sl->v + sl->h1 + 1 > y0) {
                        members[n++] = i;
                    }
                }
            }
            for (k = -1; k < n; k++) {
                int x0 = k < 0 ? 0 : pg->slot[members[k]].u + pg->slot[members[k]].w2 * 2;
                int x1 = x0 + w, minage = 0xffff, evict = 0, ok = 1;
                long area = 0;
                if (x1 > 256) {
                    continue;
                }
                for (j = 0; j < n; j++) {
                    int age;
                    sl = &pg->slot[members[j]];
                    if (sl->u >= x1 || sl->u + sl->w2 * 2 <= x0) {
                        continue;
                    }
                    age = SC_Age(sl, cur);
                    if (age == 0) {
                        ok = 0;
                        break;
                    }
                    if (age < minage) {
                        minage = age;
                    }
                    area += (long)sl->w2 * 2 * (sl->h1 + 1);
                    evict = 1;
                }
                if (!ok || (!evict && !freerec[p])) {
                    continue;
                }
                cost = evict ? SC_EvictCost(SC_COST_EVICT, minage, area) : (unsigned long)(sh - h);
                if (cost < bestcost) {
                    bestcost = cost;
                    bestpage = p;
                    bestkind = 0;
                    besta = s;
                    bestx = x0;
                }
            }
        }

        /* shelves i..j-1 not used in this frame merged into one (with the free rows below the last) */
        for (i = 0; i <= pg->numshelves; i++) {
            int span = 0, minage = 0xffff, evict = 0, toend;
            long area = 0;
            for (j = i; j < pg->numshelves && span < h; j++) {
                if (pinned[j]) {
                    break;
                }
                span += pg->shelf_h[j];
                if (count[j]) {
                    evict = 1;
                    area += shelfarea[j];
                    if (youngest[j] < minage) {
                        minage = youngest[j];
                    }
                }
            }
            if (span < h && j < pg->numshelves) {
                continue;                       /* a shelf in use is in the way */
            }
            toend = (j == pg->numshelves);
            if (toend) {
                span += 256 - pg->top;
                if (span < h || i >= SC_MAXSHELVES) {
                    continue;
                }
            }
            if (!evict && !freerec[p]) {
                continue;
            }
            if (evict) {
                cost = SC_EvictCost(SC_COST_EVICT, minage, area) + 1;
            } else {
                cost = i == pg->numshelves ? SC_COST_NEWSHELF : SC_COST_HOLE;
            }
            if (cost < bestcost) {
                bestcost = cost;
                bestpage = p;
                bestkind = toend ? 2 : 1;
                besta = i;
                bestb = j;
            }
        }
    }

    /* fallback: any shelf top, the picture reaching down across the next shelves if it must, as long
     * as nothing used in this frame is under it */
    if (bestpage < 0) {
        for (p = 0; p < numscpages; p++) {
            pg = &scpages[p];
            for (s = 0; s < pg->numshelves; s++) {
                y0 = pg->shelf_y[s];
                y1 = y0 + h;
                if (y1 > 256) {
                    break;
                }
                if (y1 > pg->top && pg->numshelves >= SC_MAXSHELVES) {
                    continue;                   /* no shelf left for the rows it takes below */
                }
                n = 0;
                for (i = 0; i < pg->numslots; i++) {
                    sl = &pg->slot[i];
                    if (sl->key >= 0 && sl->v < y1 && sl->v + sl->h1 + 1 > y0) {
                        members[n++] = i;
                    }
                }
                for (k = -1; k < n; k++) {
                    int x0 = k < 0 ? 0 : pg->slot[members[k]].u + pg->slot[members[k]].w2 * 2;
                    int x1 = x0 + w, minage = 0xffff, evict = 0, ok = 1;
                    long area = 0;
                    if (x1 > 256) {
                        continue;
                    }
                    for (j = 0; j < n; j++) {
                        int age;
                        sl = &pg->slot[members[j]];
                        if (sl->u >= x1 || sl->u + sl->w2 * 2 <= x0) {
                            continue;
                        }
                        age = SC_Age(sl, cur);
                        if (age == 0) {
                            ok = 0;
                            break;
                        }
                        if (age < minage) {
                            minage = age;
                        }
                        area += (long)sl->w2 * 2 * (sl->h1 + 1);
                        evict = 1;
                    }
                    if (!ok || (!evict && !freerec[p])) {
                        continue;
                    }
                    if (evict) {
                        cost = SC_EvictCost(SC_COST_SPANEVICT, minage, area);
                    } else {
                        int waste = pg->shelf_h[s] - h;
                        cost = SC_COST_SPAN + (waste < 0 ? -waste : waste);
                    }
                    if (cost < bestcost) {
                        bestcost = cost;
                        bestpage = p;
                        bestkind = 3;
                        besta = s;
                        bestx = x0;
                    }
                }
            }
        }
    }
    if (bestpage < 0) {
        return 0;
    }

    pg = &scpages[bestpage];
    if (bestkind == 0 || bestkind == 3) {
        int x1 = bestx + w;
        y0 = pg->shelf_y[besta];
        y1 = y0 + h;
        for (i = 0; i < pg->numslots; i++) {
            sl = &pg->slot[i];
            if (sl->key >= 0 && sl->u < x1 && sl->u + sl->w2 * 2 > bestx && sl->v < y1 &&
                sl->v + sl->h1 + 1 > y0) {
                SC_FreeSlot(pg, i);
                sc_stat_evictions++;
            }
        }
        if (y1 > pg->top) {
            /* the rows it takes below the last shelf become a shelf of their own */
            pg->shelf_y[pg->numshelves] = pg->top;
            pg->shelf_h[pg->numshelves] = y1 - pg->top;
            pg->numshelves++;
            pg->top = y1;
        }
        ux = bestx;
        vy = y0;
    } else {
        int yend;
        y0 = besta < pg->numshelves ? pg->shelf_y[besta] : pg->top;
        yend = bestkind == 2 ? 256 : pg->shelf_y[bestb];
        for (i = 0; i < pg->numslots; i++) {
            sl = &pg->slot[i];
            if (sl->key >= 0 && sl->v < yend && sl->v + sl->h1 + 1 > y0) {
                SC_FreeSlot(pg, i);
                sc_stat_evictions++;
            }
        }
        if (bestkind == 2) {
            pg->numshelves = besta + 1;
            pg->shelf_y[besta] = y0;
            pg->shelf_h[besta] = h;
            pg->top = y0 + h;
        } else {
            int span = yend - y0, merged = bestb - besta;
            int add = (span > h && pg->numshelves - merged + 2 <= SC_MAXSHELVES) ? 2 : 1;
            int delta = add - merged;
            if (delta > 0) {
                for (k = pg->numshelves - 1; k >= bestb; k--) {
                    pg->shelf_y[k + delta] = pg->shelf_y[k];
                    pg->shelf_h[k + delta] = pg->shelf_h[k];
                }
            } else if (delta < 0) {
                for (k = bestb; k < pg->numshelves; k++) {
                    pg->shelf_y[k + delta] = pg->shelf_y[k];
                    pg->shelf_h[k + delta] = pg->shelf_h[k];
                }
            }
            pg->numshelves += delta;
            pg->shelf_y[besta] = y0;
            pg->shelf_h[besta] = add == 2 ? h : span;
            if (add == 2) {
                pg->shelf_y[besta + 1] = y0 + h;
                pg->shelf_h[besta + 1] = span - h;
            }
        }
        ux = 0;
        vy = y0;
    }
    for (i = 0; i < pg->numslots && pg->slot[i].key >= 0; i++) {
    }
    if (i == pg->numslots) {
        if (pg->numslots >= SC_PAGESLOTS) {
            return 0;
        }
        pg->numslots++;
    }
    sl = &pg->slot[i];
    sl->key = -1;
    sl->u = ux;
    sl->v = vy;
    sl->w2 = w >> 1;
    sl->h1 = h - 1;
    *outpage = bestpage;
    *outslot = i;
    return 1;
}

/* Make sure an encoded picture is in VRAM this frame. Returns 0 when it cannot be drawn now. */
int SC_Cache(int key, const unsigned char *record, int *u, int *v, int *tpage)
{
    const dsprrec_t *rec = (const dsprrec_t *)record;
    scslot_t *s;
    scpage_t *pg;
    scupload_t *up;
    int w, h, p, i;

    if (key < 0 || key >= SC_MAXKEYS || !numscpages || !record) {
        return 0;
    }
    s = SC_Lookup(key);
    if (s) {
        s->last = (unsigned short)framecount;
        if (framecount < s->readyframe) {
            return 0;               /* still waiting for its upload */
        }
        pg = &scpages[scentries[key].page];
        *u = s->u + 1;
        *v = s->v;
        *tpage = getTPage(1, 0, pg->x, pg->y);
        return 1;
    }
    /* one free texel column on each side keeps flipped and clamped UVs inside the picture */
    w = ((rec->width + 1) & ~1) + 2;
    h = rec->height + 1;
    if (w > 256 || h > 256 || w * h > SC_ARENA || numscuploads >= SC_MAXUPLOADS || !SC_Place(w, h, &p, &i)) {
        sc_stat_nospace++;
        if (!sc_upload_mode) {
            sc_repack = 1;
        }
#ifdef TEST
        {
            static int reported;
            if (reported < 400) {
                int q, pinnedarea = 0, slots = 0;
                for (q = 0; q < numscpages; q++) {
                    int z;
                    for (z = 0; z < scpages[q].numslots; z++) {
                        const scslot_t *t = &scpages[q].slot[z];
                        if (t->key >= 0) {
                            slots++;
                            if (t->last == (unsigned short)framecount) {
                                pinnedarea += t->w2 * 2 * (t->h1 + 1);
                            }
                        }
                    }
                }
                reported++;
                printf("SCFAIL frame %d key %d %dx%d uploads %d slots %d pinned area %d shelves %d/%d top %d/%d\n",
                       framecount, key, w, h, numscuploads, slots, pinnedarea, scpages[0].numshelves,
                       numscpages > 1 ? scpages[1].numshelves : 0, scpages[0].top, numscpages > 1 ? scpages[1].top : 0);
            }
        }
#endif
        return 0;
    }
    pg = &scpages[p];
    s = &pg->slot[i];
    s->key = key;
    s->last = (unsigned short)framecount;
    s->readyframe = sc_upload_mode ? 0x7fffffff : 0;
    scentries[key].page = p;
    scentries[key].slot = i;
    up = &scuploads[numscuploads++];
    up->rec = record;
    up->page = p;
    up->slot = i;
    up->u = s->u;
    up->v = s->v;
    up->w = w;
    up->h = h;
    up->key = key;
    if (sc_upload_mode) {
        return 0;
    }
    *u = s->u + 1;
    *v = s->v;
    *tpage = getTPage(1, 0, pg->x, pg->y);
    return 1;
}

/* Start of a frame: nothing of it is in the cache yet, and the last frame's pictures were uploaded
 * before it was drawn. If a picture of the last frame found no room, everything goes and this frame
 * packs its pictures from scratch (at most about once a second: it uploads them all again). */
static void SC_BeginFrame(void)
{
    if (sc_repack) {
        sc_repack = 0;
        if (framecount - sc_lastrepack >= 35) {
            sc_lastrepack = framecount;
            sc_stat_repacks++;
            SC_Flush();
        }
    }
}

/* switch the upload mode; everything is uploaded again */
void SC_SetUploadMode(int mode)
{
    sc_upload_mode = mode;
    numscuploads = 0;
    SC_Flush();
}

/* Expand an encoded record to 8-bit texels (out must be cleared, stride in bytes) */
void SC_DecodeRecord(const unsigned char *record, unsigned char *out, int stride)
{
    const dsprrec_t *rec = (const dsprrec_t *)record;
    int w = rec->width, h = rec->height, bits = rec->bits, x, y, skip, count, avail;
    const unsigned char *table = record + sizeof(dsprrec_t);
    const unsigned char *runs = table + (bits < 8 ? (1 << bits) : 0);
    const unsigned long *words = (const unsigned long *)(((unsigned long)(runs + rec->runbytes) + 3) & ~3);
    unsigned long acc, mask = (1 << bits) - 1, nextw;
    unsigned char *p;

    acc = *words++;
    avail = 32;
    for (x = 0; x < w; x++) {
        y = 0;
        for (;;) {
            skip = *runs++;
            if (skip == 0xff) {
                break;
            }
            count = *runs++;
            y += skip;
            if (y + count > h) {
                return;                 /* damaged record: stop rather than write outside */
            }
            p = out + y * stride + x;
            y += count;
            while (count--) {
                unsigned long code;
                if (avail >= bits) {
                    code = acc & mask;
                    acc >>= bits;
                    avail -= bits;
                } else {
                    nextw = *words++;
                    code = (acc | (nextw << avail)) & mask;
                    acc = nextw >> (bits - avail);
                    avail = 32 - (bits - avail);
                }
                *p = bits == 8 ? (unsigned char)code : table[code];
                p += stride;
            }
        }
    }
}

/* records stored in spare VRAM slots are copied back to RAM before decoding */
extern dsprvram_t *spritevram_level;
extern int numspritevram_level;
#define SC_FETCH (12 * 1024 + 256)
static unsigned long scfetch[SC_FETCH / 4];

static const unsigned char *SC_Fetch(const unsigned char *record)
{
    const dsprvram_t *e = (const dsprvram_t *)record;
    RECT rect;
    int x0, col, words, rows;

    if (!spritevram_level || e < spritevram_level || e >= spritevram_level + numspritevram_level) {
        return record;
    }
    x0 = e->vx & ~63;
    col = e->vx & 63;
    words = (e->size + 1) >> 1;
    rows = (col + words + 63) >> 6;
    if (rows * 128 > SC_FETCH) {
        return NULL;
    }
    setRECT(&rect, x0, e->vy, 64, rows);
    StoreImage(&rect, scfetch);
    DrawSync(0);
    {
        /* an emulator that cannot read VRAM back must not feed garbage to the decoder */
        const dsprrec_t *got = (const dsprrec_t *)((const unsigned char *)scfetch + col * 2);
        if (got->width != e->hdr.width || got->height != e->hdr.height || got->bits != e->hdr.bits ||
            got->runbytes != e->hdr.runbytes) {
            sc_stat_badfetch++;
            return NULL;
        }
    }
    return (const unsigned char *)scfetch + col * 2;
}

static void SC_Upload(void)
{
    int i, used = 0, done = 0, kept = 0;
    RECT rect;

    for (i = 0; i < numscuploads; i++) {
        scupload_t *up = &scuploads[i];
        scpage_t *pg = &scpages[up->page];
        scslot_t *s = &pg->slot[up->slot];
        int size = up->w * up->h;
        const unsigned char *rec;

        if (up->slot >= pg->numslots || s->key != up->key || s->u != up->u || s->v != up->v) {
            continue;               /* pushed out before its upload */
        }
        if (sc_upload_mode == 1 && done) {
            scuploads[kept++] = *up;    /* one upload per frame: the others wait for the next frames */
            continue;
        }
        if (used + size > SC_ARENA) {
            DrawSync(0);
            used = 0;
        }
        rec = SC_Fetch(up->rec);
        /* the free columns and the free row below the picture are uploaded as transparent texels */
        memset(scarena + used, 0, size);
        if (rec) {
            SC_DecodeRecord(rec, scarena + used + 1, up->w);
        }
        setRECT(&rect, pg->x + (up->u >> 1), pg->y + up->v, up->w >> 1, up->h);
        LoadImage(&rect, (u_long *)(scarena + used));
        /* one transfer at a time on an idle GPU: nothing waits in libgpu's queue */
        DrawSync(0);
        if (rec) {
            s->readyframe = sc_upload_mode ? framecount + 1 : 0;
        } else {
            SC_FreeSlot(pg, up->slot);  /* transparent this frame, fetched again when it is needed */
        }
        sc_stat_uploads++;
        done++;
        used += (size + 3) & ~3;
    }
    numscuploads = kept;
}

/* ------------------------------------------------------------------ frame end */
void GPU_EndFrame(void)
{
    dbuf_t *db = &dbuf[curbuf];

    if (ui_head) {
        /* splice the UI chain right after the OT_UI slot marker */
        setaddr(ui_tail, getaddr(&db->ot[OT_UI]));
        setaddr(&db->ot[OT_UI], ui_head);
    }
    {
        int t0 = GPU_Clock();
        DrawSync(0);
        gpu_time_wait += (GPU_Clock() - t0) & 0xffff;
    }
    if (sc_upload_mode == 0) {
        /* new sprite cache pictures go to VRAM while the GPU is idle, before the frame is drawn */
        int t0 = GPU_Clock();
        SC_Upload();
        gpu_time_upload += (GPU_Clock() - t0) & 0xffff;
    }
    VSync(0);
    if (sc_upload_mode == 1) {
        static u_long flushcache[2][2];
        u_long *pkt = flushcache[curbuf];
        int t0 = GPU_Clock();
        SC_Upload();
        gpu_time_upload += (GPU_Clock() - t0) & 0xffff;
        /* GP0(01h): clear the texture cache before anything of this frame is drawn */
        setlen(pkt, 1);
        pkt[1] = 0x01000000;
        addPrim(db->ot + OTLEN - 1, pkt);
    }
    PutDispEnv(&db->disp);
    PutDrawEnv(&db->draw);
    DrawOTag(db->ot + OTLEN - 1);
    curbuf ^= 1;
    framecount++;
    GPU_BeginFrame();
}

/* Read back the frame that was just submitted (automated tests) */
#ifdef TEST
static u_long dumpbuf[320 * 48 / 2];

void GPU_DumpScreen(void)
{
    RECT rect;
    int y;
    dbuf_t *db = &dbuf[curbuf ^ 1];
    DrawSync(0);
    for (y = 0; y < SCREENH; y += 48) {
        setRECT(&rect, db->draw.clip.x, db->draw.clip.y + y, SCREENW, 48);
        StoreImage(&rect, dumpbuf);
        DrawSync(0);
    }
}
#else
void GPU_DumpScreen(void)
{
}
#endif
