/* m_card.c - saved games on the memory card in port 1
 *
 * One file per menu slot ("BASLUS-00000DOOM2S0".."5"). A file is the standard title block
 * (Shift-JIS title, 16x16 icon), a cardinfo_t header at 0x100 and id's savegame buffer
 * compressed with LZSS at 0x180, so that a typical level takes 1-3 of the card's 15 blocks.
 *
 * The savegame buffer does not come from the zone: it is the GPU's primitive memory (200 KB),
 * free between two frames. Compression runs in place inside it: the raw buffer starts
 * CARD_RAWGAP bytes in and the compressed stream grows from the start, always behind the input
 * still needed. Loading reads the compressed stream to the end of the same memory and expands
 * it towards the start.
 */
#include <sys/types.h>
#include <libmcrd.h>
#include "doomdef.h"
#include "doomstat.h"
#include "w_wad.h"
#include "z_zone.h"
#include "psx.h"
#include "m_card.h"

#define CARD_CHAN       0x00
#define CARD_BLOCK      8192
#define CARD_MAXFILES   15
#define CARD_INFOOFS    0x100
#define CARD_DATAOFS    0x180
#define CARD_RAWGAP     (24 * 1024)

#define LZ_WINDOW       4096
#define LZ_MINMATCH     3
#define LZ_MAXMATCH     18
#define LZ_HASHSIZE     4096
#define LZ_CHAIN        24

int card_needblocks;

static int card_started;
static int card_state = CARD_NONE;
static struct DIRENTRY card_dir[CARD_MAXFILES];
static long card_numfiles;
static u_long card_infobuf[32];         /* one 128-byte sector */
static unsigned char *card_work;
static int card_worksize;

/* ------------------------------------------------------------------ LZSS */
#define LZ_HASH(p) ((((p)[0] << 8) ^ ((p)[1] << 4) ^ (p)[2]) & (LZ_HASHSIZE - 1))

/* Groups of a control byte (bit set: literal) and eight items; a match is two bytes:
 * distance-1 (12 bits) and length-3 (4 bits). Returns the compressed size, or -1 if the output
 * would reach input that is still needed (in + n must lie behind out + gap). */
static int LZ_Compress(const unsigned char *in, int n, unsigned char *out, int gap)
{
    int *head = (int *)psx_scratch;
    int *prev = head + LZ_HASHSIZE;
    int pos = 0, op = 0, i;

    for (i = 0; i < LZ_HASHSIZE; i++) {
        head[i] = -1;
    }
    while (pos < n) {
        int ctrlpos, ctrl = 0, bit;
        if (op + 17 > gap + pos - LZ_WINDOW) {
            return -1;
        }
        ctrlpos = op++;
        for (bit = 0; bit < 8 && pos < n; bit++) {
            int bestlen = 0, bestdist = 0;
            int maxlen = n - pos;
            if (maxlen > LZ_MAXMATCH) {
                maxlen = LZ_MAXMATCH;
            }
            if (maxlen >= LZ_MINMATCH) {
                int cand = head[LZ_HASH(in + pos)];
                int chain = LZ_CHAIN;
                while (cand >= 0 && pos - cand <= LZ_WINDOW && chain-- > 0) {
                    if (in[cand + bestlen] == in[pos + bestlen] && in[cand] == in[pos]) {
                        int len = 0;
                        while (len < maxlen && in[cand + len] == in[pos + len]) {
                            len++;
                        }
                        if (len > bestlen) {
                            bestlen = len;
                            bestdist = pos - cand;
                            if (len == maxlen) {
                                break;
                            }
                        }
                    }
                    cand = prev[cand & (LZ_WINDOW - 1)];
                }
            }
            if (bestlen >= LZ_MINMATCH) {
                out[op++] = (bestdist - 1) & 0xff;
                out[op++] = (((bestdist - 1) >> 8) << 4) | (bestlen - LZ_MINMATCH);
            } else {
                bestlen = 1;
                ctrl |= 1 << bit;
                out[op++] = in[pos];
            }
            for (i = 0; i < bestlen; i++, pos++) {
                if (pos + 2 < n) {
                    int h = LZ_HASH(in + pos);
                    prev[pos & (LZ_WINDOW - 1)] = head[h];
                    head[h] = pos;
                }
            }
        }
        out[ctrlpos] = ctrl;
    }
    return op;
}

static int LZ_Decompress(const unsigned char *in, int inlen, unsigned char *out, int outlen)
{
    int ip = 0, op = 0;
    while (op < outlen) {
        int ctrl, bit;
        if (ip >= inlen) {
            return -1;
        }
        ctrl = in[ip++];
        for (bit = 0; bit < 8 && op < outlen; bit++) {
            if (ctrl & (1 << bit)) {
                if (ip >= inlen) {
                    return -1;
                }
                out[op++] = in[ip++];
            } else {
                int b0, b1, dist, len;
                if (ip + 2 > inlen) {
                    return -1;
                }
                b0 = in[ip++];
                b1 = in[ip++];
                dist = (b0 | ((b1 >> 4) << 8)) + 1;
                len = (b1 & 15) + LZ_MINMATCH;
                if (dist > op || op + len > outlen) {
                    return -1;
                }
                while (len--) {
                    out[op] = out[op - dist];
                    op++;
                }
            }
        }
    }
    return op;
}

static long M_Checksum(const unsigned char *p, int n)
{
    unsigned long s1 = 1, s2 = 0;
    while (n--) {
        s1 += *p++;
        s2 += s1;
    }
    return (long)((s2 << 16) ^ s1);
}

/* ------------------------------------------------------------------ card access */
void M_CardInit(void)
{
    if (card_started) {
        return;
    }
    MemCardInit(1);             /* 1: shares the BIOS controller driver (InitPAD) */
    MemCardStart();
    card_started = 1;
}

static long M_CardWait(void)
{
    long cmds = 0, rslt = 0;
    MemCardSync(0, &cmds, &rslt);
    return rslt;
}

static void M_CardFileName(int slot, char *name)
{
    sprintf(name, "BASLUS-00000DOOM2S%d", slot);
}

int M_CardRefresh(void)
{
    long r;
    card_numfiles = 0;
    if (!card_started) {
        return card_state = CARD_NONE;
    }
    if (!MemCardAccept(CARD_CHAN)) {
        return card_state = CARD_ERROR;
    }
    r = M_CardWait();
    if (r == McErrNotFormat) {
        return card_state = CARD_UNFORMATTED;
    }
    if (r != McErrNone && r != McErrNewCard) {
        return card_state = CARD_NONE;
    }
    if (MemCardGetDirentry(CARD_CHAN, "*", card_dir, &card_numfiles, 0, CARD_MAXFILES) != McErrNone) {
        card_numfiles = 0;
        return card_state = CARD_ERROR;
    }
    return card_state = CARD_OK;
}

static int M_CardFind(const char *name)
{
    int i;
    for (i = 0; i < card_numfiles; i++) {
        if (!strcmp(card_dir[i].name, name)) {
            return i;
        }
    }
    return -1;
}

static int M_CardBlocks(long bytes)
{
    return (bytes + CARD_BLOCK - 1) / CARD_BLOCK;
}

static int M_CardFreeBlocks(void)
{
    int i, used = 0;
    for (i = 0; i < card_numfiles; i++) {
        used += M_CardBlocks(card_dir[i].size);
    }
    return CARD_MAXFILES - used;
}

static int M_CardRead(const char *name, void *dest, long ofs, long bytes)
{
    if (!MemCardReadFile(CARD_CHAN, (char *)name, (unsigned long *)dest, ofs, bytes)) {
        return 0;
    }
    return M_CardWait() == McErrNone;
}

static int M_CardReadInfo(int slot, cardinfo_t *info)
{
    char name[24];
    M_CardFileName(slot, name);
    if (M_CardFind(name) < 0) {
        return CARD_BADSAVE;
    }
    if (!M_CardRead(name, card_infobuf, CARD_INFOOFS, 128)) {
        return CARD_ERROR;
    }
    memcpy(info, card_infobuf, sizeof(*info));
    if (memcmp(info->magic, "D2SV", 4) || info->rawsize <= 0 || info->compsize <= 0) {
        return CARD_BADSAVE;
    }
    return CARD_OK;
}

int M_CardSlotName(int slot, char *name)
{
    cardinfo_t info;
    int r;
    char fname[24];
    if (card_state != CARD_OK) {
        return 0;
    }
    M_CardFileName(slot, fname);
    if (M_CardFind(fname) < 0) {
        return 0;
    }
    r = M_CardReadInfo(slot, &info);
    if (r != CARD_OK) {
        strcpy(name, "DAMAGED SAVE");
        return 1;
    }
    memcpy(name, info.desc, 23);
    name[23] = 0;
    return 1;
}

int M_CardFormat(void)
{
    if (!card_started) {
        return CARD_NONE;
    }
    if (MemCardFormat(CARD_CHAN) != McErrNone) {
        return CARD_ERROR;
    }
    return M_CardRefresh();
}

/* ------------------------------------------------------------------ title block */
/* ASCII to full-width Shift-JIS for the memory card manager */
static unsigned short M_SjisChar(int c)
{
    static const char punct[] = "!\"#$%&'()*+,-./:;<=>?@[]_";
    static const unsigned short sjis[] = {
        0x8149, 0x8168, 0x8194, 0x8190, 0x8193, 0x8195, 0x8166, 0x8169, 0x816a, 0x8196, 0x817b,
        0x8143, 0x817c, 0x8144, 0x815e, 0x8146, 0x8147, 0x8183, 0x8181, 0x8184, 0x8148, 0x8197,
        0x816d, 0x816e, 0x8151
    };
    const char *p;
    if (c >= 'a' && c <= 'z') {
        c -= 32;
    }
    if (c >= 'A' && c <= 'Z') {
        return 0x8260 + (c - 'A');
    }
    if (c >= '0' && c <= '9') {
        return 0x824f + (c - '0');
    }
    for (p = punct; *p; p++) {
        if (*p == c) {
            return sjis[p - punct];
        }
    }
    return 0x8140;
}

static void M_CardTitle(unsigned char *hdr, int blocks, const char *desc)
{
    char title[40];
    int i, lump;

    memset(hdr, 0, CARD_DATAOFS);
    hdr[0] = 'S';
    hdr[1] = 'C';
    hdr[2] = 0x11;              /* one icon frame */
    hdr[3] = blocks;
    sprintf(title, "DOOM II %s", desc);
    for (i = 0; i < 31 && title[i]; i++) {
        unsigned short s = M_SjisChar((unsigned char)title[i]);
        hdr[4 + 2 * i] = s >> 8;
        hdr[5 + 2 * i] = s & 0xff;
    }
    lump = W_CheckNumForName("CARDICON");
    if (lump >= 0 && W_LumpLength(lump) >= 160) {
        memcpy(hdr + 0x60, W_CacheLumpNum(lump, PU_CACHE), 160);
    } else {
        hdr[0x60] = 0x00;
        hdr[0x61] = 0x80;
        hdr[0x62] = 0x1f;
        hdr[0x63] = 0x80;
        memset(hdr + 0x80, 0x11, 128);
    }
}

/* ------------------------------------------------------------------ save */
unsigned char *M_CardSaveBuffer(int *maxlen)
{
    card_work = GPU_BorrowMemory(&card_worksize);
    *maxlen = card_worksize - CARD_RAWGAP;
    return card_work + CARD_RAWGAP;
}

int M_CardSave(int slot, const char *desc, int rawlen, int skill, int episode, int map,
               const int *players)
{
    unsigned char *raw = card_work + CARD_RAWGAP;
    cardinfo_t info;
    char name[24];
    int r, comp, total, blocks, idx, i;

    r = M_CardRefresh();
    if (r != CARD_OK) {
        return r;
    }
    memset(&info, 0, sizeof(info));
    memcpy(info.magic, "D2SV", 4);
    info.rawsize = rawlen;
    info.checksum = M_Checksum(raw, rawlen);
    info.skill = skill;
    info.episode = episode;
    info.map = map;
    info.version = VERSION;
    for (i = 0; i < 4; i++) {
        info.players[i] = players[i] != 0;
    }
    strncpy(info.desc, desc, 23);

    comp = LZ_Compress(raw, rawlen, card_work + CARD_DATAOFS, CARD_RAWGAP - CARD_DATAOFS);
    if (comp < 0 || rawlen + ((comp + 127) & ~127) > card_worksize) {
        return CARD_TOOBIG;
    }
    info.compsize = comp;
    total = (CARD_DATAOFS + comp + 127) & ~127;
    memset(card_work + CARD_DATAOFS + comp, 0, total - (CARD_DATAOFS + comp));
    blocks = M_CardBlocks(total);
    M_CardTitle(card_work, blocks, desc);
    memcpy(card_work + CARD_INFOOFS, &info, sizeof(info));

    M_CardFileName(slot, name);
    idx = M_CardFind(name);
    if (idx >= 0 && M_CardBlocks(card_dir[idx].size) != blocks) {
        if (M_CardFreeBlocks() + M_CardBlocks(card_dir[idx].size) < blocks) {
            card_needblocks = blocks;
            return CARD_FULL;
        }
        MemCardDeleteFile(CARD_CHAN, name);
        idx = -1;
    }
    if (idx < 0) {
        long c;
        if (M_CardFreeBlocks() < blocks) {
            card_needblocks = blocks;
            return CARD_FULL;
        }
        c = MemCardCreateFile(CARD_CHAN, name, blocks);
        if (c != McErrNone && c != McErrAlreadyExist) {
            return c == McErrBlockFull ? CARD_FULL : CARD_ERROR;
        }
    }
    if (!MemCardWriteFile(CARD_CHAN, name, (unsigned long *)card_work, 0, total)) {
        return CARD_ERROR;
    }
    if (M_CardWait() != McErrNone) {
        return CARD_ERROR;
    }
    M_CardRefresh();
    return CARD_OK;
}

/* ------------------------------------------------------------------ load */
int M_CardLoadInfo(int slot, cardinfo_t *info)
{
    int r = M_CardRefresh();
    if (r != CARD_OK) {
        return r;
    }
    return M_CardReadInfo(slot, info);
}

unsigned char *M_CardLoadData(int slot, const cardinfo_t *info)
{
    char name[24];
    int compbytes = (info->compsize + 127) & ~127;
    unsigned char *comp;

    card_work = GPU_BorrowMemory(&card_worksize);
    if (info->rawsize + compbytes > card_worksize) {
        return NULL;
    }
    comp = card_work + card_worksize - compbytes;
    M_CardFileName(slot, name);
    if (!M_CardRead(name, comp, CARD_DATAOFS, compbytes)) {
        return NULL;
    }
    if (LZ_Decompress(comp, info->compsize, card_work, info->rawsize) != info->rawsize) {
        return NULL;
    }
    if (M_Checksum(card_work, info->rawsize) != info->checksum) {
        return NULL;
    }
    return card_work;
}

const char *M_CardMessage(int result)
{
    static char msg[64];
    switch (result) {
    case CARD_OK:
        return "game saved.";
    case CARD_NONE:
        return "no memory card in slot 1.";
    case CARD_UNFORMATTED:
        return "the memory card is not formatted.";
    case CARD_FULL:
        sprintf(msg, "memory card full: %d free blocks needed.", card_needblocks);
        return msg;
    case CARD_TOOBIG:
        return "not saved: the level is too large.";
    case CARD_BADSAVE:
        return "the saved game is damaged.";
    default:
        return "memory card error.";
    }
}
