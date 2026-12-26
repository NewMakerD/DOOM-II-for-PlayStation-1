/* d_main.c - start up, the main loop, the title screen / demo cycle and the frame drawer
 * (replaces id's d_main.c, which looked for WAD files and drew through a software frame buffer)
 */
#include "doomdef.h"
#include "doomstat.h"
#include "dstrings.h"
#include "sounds.h"
#include "z_zone.h"
#include "w_wad.h"
#include "s_sound.h"
#include "v_video.h"
#include "f_finale.h"
#include "f_wipe.h"
#include "m_argv.h"
#include "m_misc.h"
#include "m_menu.h"
#include "i_system.h"
#include "i_sound.h"
#include "i_video.h"
#include "g_game.h"
#include "hu_stuff.h"
#include "wi_stuff.h"
#include "st_stuff.h"
#include "am_map.h"
#include "p_setup.h"
#include "r_local.h"
#include "d_main.h"
#include "psx.h"

#define INVERSECOLORMAP 32

char *wadfiles[MAXWADFILES];
boolean devparm;
boolean nomonsters;
boolean respawnparm;
boolean fastparm;
boolean drone;
boolean singletics = false;
skill_t startskill;
int startepisode;
int startmap;
boolean autostart;
FILE *debugfile;
boolean advancedemo;
gamestate_t wipegamestate = GS_DEMOSCREEN;
char basedefault[1024];

/* ------------------------------------------------------------------ events */
event_t events[MAXEVENTS];
int eventhead;
int eventtail;

void D_PostEvent(event_t *ev)
{
    events[eventhead] = *ev;
    eventhead = (eventhead + 1) & (MAXEVENTS - 1);
}

void D_ProcessEvents(void)
{
    event_t *ev;
    for (; eventtail != eventhead; eventtail = (eventtail + 1) & (MAXEVENTS - 1)) {
        ev = &events[eventtail];
        if (M_Responder(ev)) {
            continue;
        }
        G_Responder(ev);
    }
}

/* ------------------------------------------------------------------ title pages */
int demosequence;
int pagetic;
char *pagename;

void D_PageTicker(void)
{
    if (--pagetic < 0) {
        D_AdvanceDemo();
    }
}

void D_PageDrawer(void)
{
    int lump = W_CheckNumForName(pagename);
    if (lump >= 0) {
        V_DrawPatch(0, 0, 0, W_CacheLumpNum(lump, PU_CACHE));
    }
}

void D_AdvanceDemo(void)
{
    advancedemo = true;
}

void R_ClearLevelData(void);

void D_LoadScreenPack(const char *name)
{
    if (strcasecmp(W_LoadedPack(PACK_SCREEN), name)) {
        S_StopMusic();
        if (W_LoadedPack(PACK_LEVEL)[0]) {
            /* The level is over: the screen's pictures overwrite its textures in VRAM, and the next level
             * is read from the disc anyway. Its pack goes first, so that the screen finds room even after a
             * long fight that filled and cut up the memory. Things and thinkers stay until the next level
             * is set up; nothing runs them in the meantime. */
            S_StopSounds();
            R_ClearLevelData();
            I_SoundLevelTable(NULL);
            W_UnloadPack(PACK_SCREEN);
            W_UnloadPack(PACK_LEVEL);
            GPU_DefaultCache();
        }
        W_LoadPack(PACK_SCREEN, name, PU_LEVEL);
        I_CdStop();
    }
}

void D_DoAdvanceDemo(void)
{
    players[consoleplayer].playerstate = PST_LIVE;
    advancedemo = false;
    usergame = false;
    paused = false;
    gameaction = ga_nothing;
    demosequence = (demosequence + 1) % 6;
    switch (demosequence) {
    case 0:
    case 4:
        D_LoadScreenPack("TITLE");
        pagetic = 35 * 11;
        gamestate = GS_DEMOSCREEN;
        pagename = "TITLEPIC";
        S_StartMusic(mus_dm2ttl);
        break;
    case 1:
        G_DeferedPlayDemo("demo1");
        break;
    case 2:
        D_LoadScreenPack("TITLE");
        pagetic = 200;
        gamestate = GS_DEMOSCREEN;
        pagename = "CREDIT";
        break;
    case 3:
        G_DeferedPlayDemo("demo2");
        break;
    case 5:
        G_DeferedPlayDemo("demo3");
        break;
    }
}

void D_StartTitle(void)
{
    gameaction = ga_nothing;
    demosequence = -1;
    D_AdvanceDemo();
}

/* ------------------------------------------------------------------ drawing */
void I_DrawPaletteTint(void);
void R_RenderPlayerView(player_t *player);
extern int r_stats_polys;
int d_showstats;

static void D_LoadingPlaque(void)
{
}

void D_Display(void)
{
    if (gamestate == GS_LEVEL && gametic && !automapactive) {
        R_RenderPlayerView(&players[displayplayer]);
        if (players[displayplayer].fixedcolormap == INVERSECOLORMAP) {
            /* invulnerability: washed out view instead of Doom's inverse grey palette */
            V_Shade(0, 0, SCREENW, VIEWH, 160, 160, 150, 0);
        }
    }
    if (gamestate == GS_LEVEL && gametic) {
        if (automapactive) {
            AM_Drawer();
        }
        v_statusbar = 1;
        ST_Drawer(false, true);
        v_statusbar = 0;
        HU_Drawer();
    }
    switch (gamestate) {
    case GS_INTERMISSION:
        WI_Drawer();
        break;
    case GS_FINALE:
        F_Drawer();
        break;
    case GS_DEMOSCREEN:
        D_PageDrawer();
        break;
    default:
        break;
    }
    if (paused) {
        int lump = W_CheckNumForName("M_PAUSE");
        if (lump >= 0) {
            V_DrawPatchDirect(126, 4, 0, W_CacheLumpNum(lump, PU_CACHE));
        }
    }
    M_Drawer();
    I_DrawPaletteTint();
    I_FinishUpdate();
}

/* ------------------------------------------------------------------ main loop */
void D_DoomLoop(void)
{
    for (;;) {
        I_StartFrame();
        TryRunTics();
        S_UpdateSounds(gamestate == GS_LEVEL ? players[consoleplayer].mo : NULL);
        D_Display();
        I_UpdateSound();
#ifdef TEST
        {
            void T_Frame(void);
            T_Frame();
        }
#endif
    }
}

void W_InitPacks(void);
void R_InitGTE(void);
void I_SoundSetTables(void);
void R_InitWeapons(void);

void D_DoomMain(void)
{
    gamemode = commercial;
    gamemission = doom2;
    language = english;
    modifiedgame = false;
    nomonsters = false;
    respawnparm = false;
    fastparm = false;
    devparm = false;
    deathmatch = 0;
    netgame = false;
    startskill = sk_medium;
    startepisode = 1;
    startmap = 1;
    autostart = false;

    printf("DOOM II for the PlayStation\n");
    Z_Init();
    I_InitGraphics();
    R_InitGTE();
    I_CdInit();
    I_InitSound();
    W_InitPacks();
    W_LoadPack(PACK_COMMON, "COMMON", PU_STATIC);
    M_LoadDefaults();
    V_Init();
    I_SoundSetTables();
    R_Init();
    R_InitWeapons();
    M_Init();
    P_Init();
    D_CheckNetGame();
    S_Init(snd_SfxVolume, snd_MusicVolume);
    HU_Init();
    ST_Init();
    printf("free zone memory after start up: %d\n", Z_FreeMemory());
#if defined(TEST) && TEST != 3
    gamestate = GS_DEMOSCREEN;
    pagename = "TITLEPIC";
    pagetic = 1000000;
#else
    D_StartTitle();
#endif
    D_DoomLoop();
}
