/* w_wad.c - id's lump API on top of the packs of DOOM2.DAT
 *
 * Lump numbers are (slot << 12) | index. Pack entries of kind RAM are read when the pack is loaded,
 * TEMP entries (the raw map lumps) when they are first asked for; both live in zone memory and are
 * read again from the CD if the zone purged them. VRAM and SPU entries are uploaded while loading.
 * Pictures listed in a UIDIR entry become lumps of their own (the record starts like a patch_t).
 */
#include "doomdef.h"
#include "doomstat.h"
#include "i_system.h"
#include "z_zone.h"
#include "w_wad.h"
#include "psx.h"
#include <libspu.h>

typedef struct {
    char name[8];
    int kind;
    int size;
    int sector;             /* absolute sector in DOOM2.DAT, -1 for pictures from a UIDIR */
    int tag;
    void *data;
    unsigned long spuaddr;  /* SPU entries */
} wlump_t;

typedef struct {
    char name[16];
    int numlumps;
    wlump_t *lumps;
} wpack_t;

static dtocentry_t *toc;
static int numtoc;
static wpack_t packs[NUMPACKSLOTS];

/* the pack whose song instruments (MUSDATA) are in SPU RAM now: level and screen packs share the
 * area, so returning to a screen whose pack stayed loaded may need them again */
static int music_slot = -1;
static char music_pack[16];

/* id globals some code still refers to */
int numlumps;
void **lumpcache;
lumpinfo_t *lumpinfo;

static int NameMatch(const char *a, const char *b)
{
    int i;
    for (i = 0; i < 8; i++) {
        int ca = a[i], cb = b[i];
        if (ca >= 'a' && ca <= 'z') {
            ca -= 32;
        }
        if (cb >= 'a' && cb <= 'z') {
            cb -= 32;
        }
        if (ca != cb) {
            return 0;
        }
        if (!ca) {
            return 1;
        }
    }
    return 1;
}

static void CopyName(char *dst, const char *src)
{
    int i;
    for (i = 0; i < 8; i++) {
        dst[i] = src[i];
        if (!src[i]) {
            for (; i < 8; i++) {
                dst[i] = 0;
            }
            break;
        }
    }
}

void W_InitPacks(void)
{
    dtoc_t *head;
    unsigned char *buf = psx_scratch;
    int size;

    I_CdRead(0, 1, buf);
    head = (dtoc_t *)buf;
    if (head->magic[0] != 'D' || head->magic[1] != '2' || head->magic[2] != 'D' || head->magic[3] != 'T') {
        I_Error("DOOM2.DAT is damaged");
    }
    numtoc = head->numpacks;
    size = sizeof(dtoc_t) + numtoc * sizeof(dtocentry_t);
    if (size > DSECTOR) {
        I_CdRead(0, (size + DSECTOR - 1) / DSECTOR, buf);
    }
    toc = (dtocentry_t *)Z_Malloc(numtoc * sizeof(dtocentry_t), PU_STATIC, NULL);
    memcpy(toc, buf + sizeof(dtoc_t), numtoc * sizeof(dtocentry_t));
}

static dtocentry_t *FindToc(const char *name)
{
    int i;
    for (i = 0; i < numtoc; i++) {
        if (!strcasecmp(toc[i].name, name)) {
            return &toc[i];
        }
    }
    return NULL;
}

int W_PackExists(const char *name)
{
    return FindToc(name) != NULL;
}

static void LoadSpu(int sector, int total, unsigned long addr);

/* make sure SPU RAM holds the instrument samples that go with the bank lump */
void W_EnsureMusicSamples(int banklump)
{
    int slot = banklump >> 12, i;
    wpack_t *pk;
    if (slot < 0 || slot >= NUMPACKSLOTS) {
        return;
    }
    pk = &packs[slot];
    if (music_slot == slot && !strcmp(music_pack, pk->name)) {
        return;
    }
    for (i = 0; i < pk->numlumps; i++) {
        wlump_t *lp = &pk->lumps[i];
        if (lp->kind == PK_SPU && NameMatch(lp->name, "MUSDATA")) {
            LoadSpu(lp->sector, lp->size, lp->spuaddr);
            I_CdStop();
            music_slot = slot;
            strncpy(music_pack, pk->name, 15);
            return;
        }
    }
}

const char *W_LoadedPack(int slot)
{
    return packs[slot].lumps ? packs[slot].name : "";
}

void W_UnloadPack(int slot)
{
    wpack_t *pk = &packs[slot];
    int i;
    if (!pk->lumps) {
        return;
    }
    for (i = 0; i < pk->numlumps; i++) {
        if (pk->lumps[i].data && pk->lumps[i].sector >= 0) {
            Z_Free(pk->lumps[i].data);
        }
    }
    Z_Free(pk->lumps);
    pk->lumps = NULL;
    pk->numlumps = 0;
    pk->name[0] = 0;
}

/* stream an entry through the scratch buffer to VRAM */
static void LoadVram(int sector, const dpackentry_t *e)
{
    int rowbytes = e->w * 2;
    int total = e->size, done = 0, have = 0, y = 0;
    int chunk = (PSX_SCRATCH_SIZE / DSECTOR) * DSECTOR;
    unsigned char *buf = psx_scratch;
    RECT rect;

    if (rowbytes > chunk - DSECTOR) {
        I_Error("LoadVram: row too wide");
    }
    while (y < e->h) {
        int rows;
        if (have < rowbytes || done < total) {
            int n = (chunk - have) / DSECTOR;
            int left = (total - done + DSECTOR - 1) / DSECTOR;
            if (n > left) {
                n = left;
            }
            if (n > 0) {
                I_CdRead(sector + done / DSECTOR, n, buf + have);
                have += n * DSECTOR;
                done += n * DSECTOR;
            }
        }
        rows = have / rowbytes;
        if (rows > e->h - y) {
            rows = e->h - y;
        }
        if (rows <= 0) {
            I_Error("LoadVram: short entry");
        }
        setRECT(&rect, e->x, e->y + y, e->w, rows);
        LoadImage(&rect, (u_long *)buf);
        DrawSync(0);
        y += rows;
        have -= rows * rowbytes;
        if (have > 0) {
            memmove(buf, buf + rows * rowbytes, have);
        }
    }
}

static void LoadSpu(int sector, int total, unsigned long addr)
{
    int done = 0;
    int chunk = (PSX_SCRATCH_SIZE / DSECTOR) * DSECTOR;

    while (done < total) {
        int n = total - done;
        if (n > chunk) {
            n = chunk;
        }
        I_CdRead(sector + done / DSECTOR, (n + DSECTOR - 1) / DSECTOR, psx_scratch);
        SpuSetTransferMode(SpuTransByDMA);
        SpuSetTransferStartAddr(addr + done);
        SpuWrite(psx_scratch, (n + 63) & ~63);
        SpuIsTransferCompleted(SPU_TRANSFER_WAIT);
        done += n;
    }
}

static void *ReadEntry(wlump_t *lp)
{
    int sectors = (lp->size + DSECTOR - 1) / DSECTOR;
    Z_Malloc(sectors * DSECTOR + 4, lp->tag, &lp->data);
    I_CdRead(lp->sector, sectors, lp->data);
    return lp->data;
}

int W_LoadPack(int slot, const char *name, int tag)
{
    dtocentry_t *te = FindToc(name);
    wpack_t *pk = &packs[slot];
    dpack_t *head;
    dpackentry_t *ents;
    int i, n, headersectors, base, extra, order[256], k;
    unsigned char *hdr;

    if (!te) {
        I_Error("W_LoadPack: %s is missing", name);
    }
    W_UnloadPack(slot);
    base = te->sector;
    I_CdRead(base, 1, psx_scratch);
    head = (dpack_t *)psx_scratch;
    headersectors = head->headersize / DSECTOR;
    n = head->numentries;
    if (n > 256 || headersectors * DSECTOR > PSX_SCRATCH_SIZE) {
        I_Error("W_LoadPack: %s has a bad header", name);
    }
    hdr = (unsigned char *)Z_Malloc(headersectors * DSECTOR, PU_STATIC, NULL);
    I_CdRead(base, headersectors, hdr);
    ents = (dpackentry_t *)(hdr + sizeof(dpack_t));

    /* pictures from UIDIR entries become extra lumps */
    extra = 0;
    for (i = 0; i < n; i++) {
        if (NameMatch(ents[i].name, "UIDIR") && ents[i].kind == PK_RAM) {
            extra += (ents[i].size - 4) / sizeof(duientry_t);
        }
    }
    pk->lumps = (wlump_t *)Z_Malloc((n + extra) * sizeof(wlump_t), PU_STATIC, NULL);
    memset(pk->lumps, 0, (n + extra) * sizeof(wlump_t));
    strncpy(pk->name, name, 15);
    pk->numlumps = n;
    for (i = 0; i < n; i++) {
        wlump_t *lp = &pk->lumps[i];
        CopyName(lp->name, ents[i].name);
        lp->kind = ents[i].kind;
        lp->size = ents[i].size;
        lp->sector = base + ents[i].offset / DSECTOR;
        lp->tag = tag;
        lp->data = NULL;
    }

    /* read in file order */
    for (i = 0; i < n; i++) {
        order[i] = i;
    }
    for (i = 1; i < n; i++) {
        int v = order[i];
        k = i - 1;
        while (k >= 0 && ents[order[k]].offset > ents[v].offset) {
            order[k + 1] = order[k];
            k--;
        }
        order[k + 1] = v;
    }
    for (k = 0; k < n; k++) {
        dpackentry_t *e;
        wlump_t *lp;
        i = order[k];
        e = &ents[i];
        lp = &pk->lumps[i];
        switch (e->kind) {
        case PK_RAM:
            ReadEntry(lp);
            break;
        case PK_VRAM:
            LoadVram(lp->sector, e);
            break;
        case PK_SPU:
            lp->spuaddr = (unsigned short)e->x | ((unsigned long)(unsigned short)e->y << 16);
            LoadSpu(lp->sector, lp->size, lp->spuaddr);
            if (NameMatch(lp->name, "MUSDATA")) {
                music_slot = slot;
                strncpy(music_pack, name, 15);
            }
            break;
        default:
            break;
        }
    }
    Z_Free(hdr);

    /* register pictures */
    for (i = 0; i < n; i++) {
        wlump_t *lp = &pk->lumps[i];
        if (lp->kind == PK_RAM && NameMatch(lp->name, "UIDIR") && lp->data) {
            int count = *(long *)lp->data, j;
            duientry_t *de = (duientry_t *)((char *)lp->data + 4);
            if (count > extra) {
                count = extra;
            }
            for (j = 0; j < count; j++) {
                wlump_t *vp = &pk->lumps[pk->numlumps++];
                CopyName(vp->name, de[j].name);
                vp->kind = PK_RAM;
                vp->size = sizeof(uipic_t);
                vp->sector = -1;
                vp->tag = tag;
                vp->data = &de[j].pic;
            }
        }
    }
    printf("pack %s: %d lumps\n", name, pk->numlumps);
    return 1;
}

void *W_PackEntry(int slot, const char *name, int *size)
{
    wpack_t *pk = &packs[slot];
    int i;
    for (i = 0; i < pk->numlumps; i++) {
        if (NameMatch(pk->lumps[i].name, name)) {
            if (size) {
                *size = pk->lumps[i].size;
            }
            return W_CacheLumpNum((slot << 12) | i, pk->lumps[i].tag);
        }
    }
    if (size) {
        *size = 0;
    }
    return NULL;
}

static const int search_order[NUMPACKSLOTS] = {PACK_SCREEN, PACK_LEVEL, PACK_DEMO, PACK_COMMON};

int W_CheckNumForName(char *name)
{
    int s, i;
    for (s = 0; s < NUMPACKSLOTS; s++) {
        wpack_t *pk = &packs[search_order[s]];
        for (i = pk->numlumps - 1; i >= 0; i--) {
            if (NameMatch(pk->lumps[i].name, name)) {
                return (search_order[s] << 12) | i;
            }
        }
    }
    /* a level that is not loaded yet (G_SecretExitLevel asks for MAP31) */
    if ((name[0] == 'm' || name[0] == 'M') && (name[1] == 'a' || name[1] == 'A') && W_PackExists(name)) {
        return 0x7fff;
    }
    return -1;
}

int W_GetNumForName(char *name)
{
    int i = W_CheckNumForName(name);
    if (i < 0) {
        I_Error("W_GetNumForName: %.8s not found!", name);
    }
    return i;
}

static wlump_t *LumpPtr(int lump)
{
    int slot = lump >> 12, idx = lump & 0xfff;
    if (slot < 0 || slot >= NUMPACKSLOTS || idx >= packs[slot].numlumps) {
        I_Error("W: bad lump %d", lump);
    }
    return &packs[slot].lumps[idx];
}

int W_LumpLength(int lump)
{
    return LumpPtr(lump)->size;
}

void *W_CacheLumpNum(int lump, int tag)
{
    wlump_t *lp = LumpPtr(lump);
    if (!lp->data) {
        if (lp->sector < 0 || lp->kind == PK_MARKER) {
            return NULL;
        }
        lp->tag = tag < PU_PURGELEVEL ? tag : lp->tag;
        ReadEntry(lp);
    } else if (lp->sector >= 0 && tag < PU_PURGELEVEL) {
        Z_ChangeTag(lp->data, tag);
    }
    return lp->data;
}

void *W_CacheLumpName(char *name, int tag)
{
    return W_CacheLumpNum(W_GetNumForName(name), tag);
}

void W_ReadLump(int lump, void *dest)
{
    void *p = W_CacheLumpNum(lump, PU_CACHE);
    memcpy(dest, p, W_LumpLength(lump));
}

void W_Reload(void)
{
}
