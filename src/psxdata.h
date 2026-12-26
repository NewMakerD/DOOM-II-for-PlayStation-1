/* psxdata.h - layout of DOOM2.DAT (written by tools/convert.py) */
#ifndef __PSXDATA__
#define __PSXDATA__

#define DSECTOR 2048

/* DOOM2.DAT: table of contents in the first sector(s) */
typedef struct {
    char magic[4];                  /* "D2DT" */
    unsigned long numpacks;
} dtoc_t;

typedef struct {
    char name[16];
    unsigned long sector;           /* relative to the start of DOOM2.DAT */
    unsigned long size;
} dtocentry_t;

/* a pack: header sector(s), then sector aligned entries */
typedef struct {
    char magic[4];                  /* "DPSX" */
    unsigned long version;
    unsigned long numentries;
    unsigned long headersize;
} dpack_t;

enum { PK_RAM, PK_VRAM, PK_SPU, PK_TEMP, PK_MARKER };

typedef struct {
    char name[8];
    unsigned long offset;           /* bytes from the start of the pack, multiple of 2048 */
    unsigned long size;
    unsigned short kind;
    unsigned short flags;
    short x, y, w, h;               /* VRAM rectangle; SPU address = x | y << 16 */
    unsigned long reserved;         /* entries are 32 bytes */
} dpackentry_t;

/* TEXNAMES */
typedef struct {
    char name[8];
    short width, height;
    unsigned short flags, pad;
} dtexname_t;

/* SPRINFO: header, defs[numsprites], frames[numframes], lumps[numlumps] */
typedef struct {
    unsigned long numsprites, numframes, numlumps;
} dsprinfo_t;

typedef struct {
    unsigned short numframes, firstframe;
} dsprdef_t;

typedef struct {
    short width, height, leftoffset, topoffset;
} dsprlump_t;

/* level TEXTURES / FLATS: header, records[numlocal], short map[numglobal] */
typedef struct {
    unsigned long numlocal, numglobal;
} dtexheader_t;

#define TF_4BIT  1
#define TF_MASKED 2
#define TF_HALF  4

typedef struct {
    unsigned short tpage, clut;
    unsigned char u, v;
    unsigned char flags, shift;
    unsigned short width, height;   /* stored repeat size in full resolution texels */
} dtexture_t;

/* SPRITES / WEAPONS: header, long offset[numlumps], RAM records, VRAM table[numvram].
 * offset >= 0: RAM record; -1: absent; <= -2: VRAM table entry (-2 - offset) */
typedef struct {
    unsigned long numlumps;
    unsigned long ramsize;
    unsigned long numvram;
    unsigned long pad;
} dsprdata_t;

/* encoded sprite record (see tools/spritecodec.py) */
typedef struct {
    unsigned short width, height;   /* stored size */
    unsigned char bits, flags;
    unsigned short runbytes;
    short fullwidth, fullheight;    /* as Doom positions the picture */
    short leftoffset, topoffset;
} dsprrec_t;

#define SR_HALF 1

/* a sprite record kept in a spare VRAM slot (64 words per row) */
typedef struct {
    dsprrec_t hdr;
    unsigned short vx, vy;          /* VRAM word position of the first byte */
    unsigned long size;             /* bytes */
} dsprvram_t;

/* SSPOLYS: header, {first, count}[numss], {x, y}[numverts] in 1/(1<<shift) map units */
typedef struct {
    unsigned long numss, numverts, shift;
} dpolyheader_t;

typedef struct {
    unsigned short first, count;
} dpolyindex_t;

/* SFXTAB: NUMSFX entries */
typedef struct {
    unsigned long addr;             /* SPU address, 0 = not loaded */
    unsigned short pitch;
    unsigned short tics;
} dsfx_t;

/* MAPINFO */
typedef struct {
    unsigned short numcachepages;
    unsigned short skytexture;
    struct {
        unsigned short x, y;
    } cachepage[4];
} dmapinfo_t;

/* UIDIR: count, then {name[8], uipic_t} */
#define UF_RAM 1

typedef struct {
    unsigned short tpage, clut;
    unsigned char u, v;
    short x, w;
} uipart_t;

typedef struct {
    short width, height, leftoffset, topoffset;     /* same layout as patch_t */
    unsigned char flags, numparts;
    unsigned short pad;
    unsigned long dataofs;                          /* UF_RAM: offset of the record in UIDATA */
    uipart_t part[2];
} uipic_t;

typedef struct {
    char name[8];
    uipic_t pic;
} duientry_t;

#endif
