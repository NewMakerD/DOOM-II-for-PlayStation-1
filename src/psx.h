/* psx.h - PlayStation platform layer shared by the i_*, r_ps1 and v_video modules */
#ifndef __PSX__
#define __PSX__

#include <sys/types.h>
#include <libetc.h>
#include <libgte.h>
#include <libgpu.h>
#include "psxdata.h"

#define SCREENW 320
#define SCREENH 240
#define VIEWH   208             /* 3D view: Doom's 168 lines stretched to 208 */
#define SBARY   208             /* status bar (32 lines, unscaled) */

/* ordering table: slot 0 is drawn last */
#define OT_UI       0
#define OT_PSPRITE  1
#define OT_WORLD    2
#define MAXVISSUB   720
#define OTLEN       (OT_WORLD + 4 * MAXVISSUB + 2)
#define PRIMBUF_SIZE (100 * 1024)

/* sprite cache: 8-bit pages of 256x256 texels */
#define SC_MAXPAGES 4

extern int r_pal, r_vsyncrate;
extern u_long *ot;
extern int framecount;
extern unsigned short main_clut;

void GPU_Init(void);
void GPU_BeginFrame(void);
void GPU_EndFrame(void);
void GPU_SetCachePages(int count, const unsigned short *xy);
void GPU_DefaultCache(void);
void *R_AllocPrim(int size);
unsigned char *GPU_BorrowMemory(int *size);
void R_AddUI(void *prim);           /* appended in order, drawn on top of everything */
void GPU_DumpScreen(void);
int GPU_Clock(void);
int GPU_Fine(void);

/* sprite cache: key = sprite lump (0..numlumps-1) or SC_UIKEY + picture index */
#define SC_UIKEY 2048
#define SC_MAXKEYS (SC_UIKEY + 512)
int SC_Cache(int key, const unsigned char *record, int *u, int *v, int *tpage);
void SC_Touch(int key);
void SC_Flush(void);
void SC_DecodeRecord(const unsigned char *rec, unsigned char *out, int stride);

/* UI drawing helpers (v_video.c) */
void V_DrawPicXY(const uipic_t *pic, int x, int y, int w, int h, int color, int flip);
void V_FillRect(int x, int y, int w, int h, int r, int g, int b);
void V_Shade(int x, int y, int w, int h, int r, int g, int b, int mode);
void V_DrawSpriteLump(int x, int y, int lump, int flip);
void V_DrawFlatTiled(const char *name);
extern int v_statusbar;
int V_ScaleY(int y);

#define PSX_SCRATCH_SIZE (40 * 1024)
extern unsigned char psx_scratch[];

/* CD */
void I_CdInit(void);
int I_CdRead(int sector, int count, void *dest);
void I_CdStop(void);
extern int cd_datafile_sector;

/* packs (w_wad.c) */
#define PACK_COMMON 0
#define PACK_LEVEL  1
#define PACK_SCREEN 2
#define PACK_DEMO   3
#define NUMPACKSLOTS 4
int W_LoadPack(int slot, const char *name, int tag);
void W_UnloadPack(int slot);
int W_PackExists(const char *name);
void *W_PackEntry(int slot, const char *name, int *size);
const char *W_LoadedPack(int slot);

/* level data for the renderer (r_ps1.c) */
void R_LoadLevelData(void);
void R_FixNodeBoxes(void);
extern int numspritelumps_global;
extern dsprlump_t *sprlumpinfo;
extern unsigned char *spritedata_level;
extern long *spriteofs_level;
extern unsigned char *spritedata_weapons;
extern long *spriteofs_weapons;
const unsigned char *R_SpriteRecord(int lump);

/* sound */
void I_SoundLevelTable(const dsfx_t *table);

/* pad */
void I_ReadPad(void);
extern int pad_forward, pad_side, pad_turn;   /* DualShock sticks, per tic */

/* d_net.c: forget the time spent in a long blocking operation */
void D_ResyncTime(void);

#endif
