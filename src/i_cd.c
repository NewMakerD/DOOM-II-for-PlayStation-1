/* i_cd.c - reading DOOM2.DAT from the CD; the motor is stopped whenever nothing is loading */
#include "doomdef.h"
#include "i_system.h"
#include "psx.h"
#include <libcd.h>

int cd_datafile_sector;
static int cd_ready;
static int cd_spinning;
int cd_debug = 0;

void I_CdInit(void)
{
    CdlFILE fp;
    u_char mode = CdlModeSpeed;
    int tries;

    if (!CdInit()) {
        I_Error("CD drive not found");
    }
    for (tries = 0; tries < 10; tries++) {
        if (CdSearchFile(&fp, "\\DOOM2.DAT;1")) {
            break;
        }
        VSync(30);
    }
    if (tries == 10) {
        I_Error("DOOM2.DAT not found on the CD");
    }
    cd_datafile_sector = CdPosToInt(&fp.pos);
    CdControlB(CdlSetmode, &mode, 0);
    VSync(3);
    cd_ready = 1;
    cd_spinning = 1;
    printf("cd: DOOM2.DAT at sector %d, %d bytes\n", cd_datafile_sector, (int)fp.size);
}

/* read whole 2048-byte sectors (relative to DOOM2.DAT) */
int I_CdRead(int sector, int count, void *dest)
{
    CdlLOC loc;
    int tries, result;

    if (count <= 0) {
        return 1;
    }
    for (tries = 0; tries < 12; tries++) {
        CdIntToPos(cd_datafile_sector + sector, &loc);
        if (cd_debug) {
            printf("cd: read %d+%d (%d) loc %02x:%02x:%02x\n", cd_datafile_sector, sector, count, loc.minute,
                   loc.second, loc.sector);
        }
        if (!CdControlB(CdlSetloc, (u_char *)&loc, 0)) {
            continue;
        }
        if (!CdRead(count, (u_long *)dest, CdlModeSpeed)) {
            continue;
        }
        cd_spinning = 1;
        result = CdReadSync(0, 0);
        if (result == 0) {
            return 1;
        }
        printf("cd: read error at %d (%d sectors), retry %d\n", sector, count, tries);
        VSync(10);
    }
    I_Error("CD read error (sector %d)", sector);
    return 0;
}

/* everything is in memory: let an old drive rest */
void I_CdStop(void)
{
    if (cd_ready && cd_spinning) {
        CdControlB(CdlStop, 0, 0);
        cd_spinning = 0;
    }
}
