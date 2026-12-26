/* i_system.c - memory, timing and fatal errors on the PlayStation */
#include "doomdef.h"
#include "doomstat.h"
#include "d_ticcmd.h"
#include "i_system.h"
#include "i_video.h"
#include "z_zone.h"
#include "psx.h"
#include <libapi.h>
#include <malloc.h>

int mb_used = 2;
static ticcmd_t emptycmd;
static int zone_size;

ticcmd_t *I_BaseTiccmd(void)
{
    return &emptycmd;
}

int I_GetHeapSize(void)
{
    return zone_size;
}

/* the zone gets the biggest block malloc can give */
byte *I_ZoneBase(int *size)
{
    int sz = 1900 * 1024;
    byte *p;
    while (sz > 256 * 1024) {
        p = (byte *)malloc(sz);
        if (p) {
            *size = sz;
            zone_size = sz;
            printf("zone: %d bytes at %08x\n", sz, (unsigned)p);
            return p;
        }
        sz -= 4 * 1024;
    }
    I_Error("I_ZoneBase: no memory");
    return NULL;
}

/* game tics (35 Hz) from the vertical blank counter */
int I_GetTime(void)
{
    return (VSync(-1) * TICRATE) / r_vsyncrate;
}

void I_Init(void)
{
}

void I_Quit(void)
{
    I_Error("Thanks for playing!");
}

void I_WaitVBL(int count)
{
    VSync(count > 1 ? count / 2 : 1);
}

void I_BeginRead(void)
{
}

void I_EndRead(void)
{
}

byte *I_AllocLow(int length)
{
    return (byte *)Z_Malloc(length, PU_STATIC, NULL);
}

void I_Tactile(int on, int off, int total)
{
}

/* print the message on the screen with the BIOS font and stop */
void I_Error(char *error, ...)
{
    static int in_error;
    char msg[256];
    va_list ap;
    DRAWENV draw;
    DISPENV disp;
    int i;

    va_start(ap, error);
    vsprintf(msg, error, ap);
    va_end(ap);
    printf("I_Error: %s\n", msg);
    if (in_error) {
        for (;;) {
        }
    }
    in_error = 1;
    DrawSync(0);
    SetDefDrawEnv(&draw, 0, 0, 320, 240);
    SetDefDispEnv(&disp, 0, 0, 320, 240);
    if (r_pal) {
        disp.screen.y = 24;
        disp.screen.h = 240;
    }
    draw.isbg = 1;
    setRGB0(&draw, 60, 0, 0);
    PutDrawEnv(&draw);
    PutDispEnv(&disp);
    FntLoad(960, 256);
    SetDumpFnt(FntOpen(16, 40, 288, 180, 0, 512));
    SetDispMask(1);
    for (i = 0; i < 3; i++) {
        PutDrawEnv(&draw);
        FntPrint("DOOM II\n\n%s\n", msg);
        FntFlush(-1);
        DrawSync(0);
        VSync(0);
    }
    for (;;) {
        VSync(0);
    }
}
