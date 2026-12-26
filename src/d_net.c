/* d_net.c - single player tic handling (replaces id's network code) */
#include "doomdef.h"
#include "doomstat.h"
#include "d_event.h"
#include "d_net.h"
#include "m_menu.h"
#include "i_system.h"
#include "i_video.h"
#include "g_game.h"
#include "d_main.h"
#include "psx.h"

doomcom_t *doomcom;
doomdata_t *netbuffer;
static doomcom_t doomcom_local;
static doomdata_t netbuffer_local;

ticcmd_t localcmds[BACKUPTICS];
ticcmd_t netcmds[MAXPLAYERS][BACKUPTICS];
int nettics[MAXNETNODES];
boolean nodeingame[MAXNETNODES];
boolean remoteresend[MAXNETNODES];
int resendto[MAXNETNODES];
int resendcount[MAXNETNODES];
int nodeforplayer[MAXPLAYERS];
int maketic;
int lastnettic;
int skiptics;
int ticdup;
int maxsend;
boolean reboundpacket;
doomdata_t reboundstore;

static int gametime;
int d_time_tics;

void D_ProcessEvents(void);
void D_DoAdvanceDemo(void);

void D_CheckNetGame(void)
{
    int i;
    doomcom = &doomcom_local;
    netbuffer = &netbuffer_local;
    memset(doomcom, 0, sizeof(*doomcom));
    doomcom->id = DOOMCOM_ID;
    doomcom->numplayers = doomcom->numnodes = 1;
    doomcom->deathmatch = false;
    doomcom->consoleplayer = 0;
    doomcom->ticdup = 1;
    doomcom->extratics = 0;
    for (i = 0; i < MAXNETNODES; i++) {
        nodeingame[i] = false;
        nettics[i] = 0;
        remoteresend[i] = false;
        resendto[i] = 0;
    }
    nodeingame[0] = true;
    consoleplayer = displayplayer = 0;
    playeringame[0] = true;
    for (i = 1; i < MAXPLAYERS; i++) {
        playeringame[i] = false;
    }
    netgame = false;
    ticdup = 1;
    maxsend = BACKUPTICS / 2;
    gametime = I_GetTime();
}

/* build ticcmds for the tics that have passed */
void NetUpdate(void)
{
    int nowtime, newtics, i;

    nowtime = I_GetTime();
    newtics = nowtime - gametime;
    gametime = nowtime;
    if (newtics <= 0) {
        return;
    }
    if (newtics > BACKUPTICS / 2) {
        newtics = BACKUPTICS / 2;
    }
    for (i = 0; i < newtics; i++) {
        I_StartTic();
        D_ProcessEvents();
        if (maketic - gametic >= BACKUPTICS / 2 - 1) {
            break;
        }
        G_BuildTiccmd(&localcmds[maketic % BACKUPTICS]);
        netcmds[consoleplayer][maketic % BACKUPTICS] = localcmds[maketic % BACKUPTICS];
        maketic++;
    }
}

/* after loading: do not replay the time spent reading the CD */
void D_ResyncTime(void)
{
    gametime = I_GetTime();
}

void D_QuitNetGame(void)
{
}

extern boolean advancedemo;

void TryRunTics(void)
{
    int counts;

    NetUpdate();
    while (maketic <= gametic) {
        NetUpdate();
    }
    counts = maketic - gametic;
    while (counts--) {
        int t0 = GPU_Clock();
        if (advancedemo) {
            D_DoAdvanceDemo();
        }
        M_Ticker();
        G_Ticker();
        gametic++;
        d_time_tics += (GPU_Clock() - t0) & 0xffff;
    }
}
