/* t_test.c - scripted runs for automated checks in an emulator (built with -DTEST=n only) */
#ifdef TEST
#include "doomdef.h"
#include "doomstat.h"
#include "d_main.h"
#include "g_game.h"
#include "p_local.h"
#include "z_zone.h"
#include "psx.h"

typedef struct {
    int tics;               /* run this many game tics */
    unsigned long pad;      /* buttons held */
    int shot;               /* take a screenshot at the end */
    int warp;               /* 1: teleport to x, y, angle (degrees) first */
    int x, y, angle;
    int action;             /* 1: new game on map x (skill y), 2: exit level, 3: debug frame,
                               4: hold the sticks at LX = x, LY = y, RX = angle */
} teststep_t;

#if TEST == 1
static const teststep_t script[] = {
    {1, 0, 0, 0, 1, 2, 0, 1},
    {40, 0, 1, 0, 0, 0, 0, 0},
    {30, PADLup, 1, 0, 0, 0, 0, 0},
    {20, PADLleft, 1, 0, 0, 0, 0, 0},
    {35, PADLup, 1, 0, 0, 0, 0, 0},
    {30, PADRleft, 1, 0, 0, 0, 0, 0},
    {20, PADselect, 1, 0, 0, 0, 0, 0},
    {20, 0, 1, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 3
/* attract mode: title screen and demos, a picture every two seconds */
static const teststep_t script[] = {
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 4
/* memory card: save from the menu, walk on, load the game back */
#define PRESS(b) {2, b, 0, 0, 0, 0, 0, 0}, {4, 0, 0, 0, 0, 0, 0, 0}
static const teststep_t script[] = {
    {1, 0, 0, 0, 1, 2, 0, 1},
    {40, 0, 1, 0, 0, 0, 0, 0},
    {30, PADLup, 1, 0, 0, 0, 0, 0},
    {10, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADstart), PRESS(PADLdown), PRESS(PADLdown), PRESS(PADLdown),
    {2, PADRdown, 0, 0, 0, 0, 0, 0},
    {20, 0, 1, 0, 0, 0, 0, 0},
    {2, PADRdown, 0, 0, 0, 0, 0, 0},
    {30, 0, 1, 0, 0, 0, 0, 0},
    {40, PADLup, 1, 0, 0, 0, 0, 0},
    {20, PADLleft, 1, 0, 0, 0, 0, 0},
    PRESS(PADstart), PRESS(PADLup),
    {2, PADRdown, 0, 0, 0, 0, 0, 0},
    {20, 0, 1, 0, 0, 0, 0, 0},
    {2, PADRdown, 0, 0, 0, 0, 0, 0},
    {40, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADstart), PRESS(PADLdown),
    {2, PADRdown, 0, 0, 0, 0, 0, 0},
    {20, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRright), PRESS(PADstart),
    {10, 0, 1, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 5
/* screens: intermission, finale text, next level; MAP30 ending and the cast */
#define PRESS(b) {2, b, 0, 0, 0, 0, 0, 0}, {6, 0, 0, 0, 0, 0, 0, 0}
#define EXITLEVEL {1, 0, 0, 0, 0, 0, 0, 2}
static const teststep_t script[] = {
    {1, 0, 0, 0, 6, 2, 0, 1},
    {40, 0, 1, 0, 0, 0, 0, 0},
    EXITLEVEL,
    {60, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {40, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {40, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {80, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {60, 0, 1, 0, 0, 0, 0, 0},
    {1, 0, 0, 0, 30, 2, 0, 1},
    {40, 0, 1, 0, 0, 0, 0, 0},
    EXITLEVEL,
    {60, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {40, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {80, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {80, 0, 1, 0, 0, 0, 0, 0},
    {80, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {60, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {60, 0, 1, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 6
/* performance: stand still at the start of heavy maps */
#define PERF(m) {1, 0, 0, 0, m, 2, 0, 1}, {45, 0, 0, 0, 0, 0, 0, 0}, {70, 0, 1, 0, 0, 0, 0, 0}
static const teststep_t script[] = {
    PERF(1), PERF(7), PERF(11), PERF(12), PERF(13), PERF(27),
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 7
/* one frame of MAP27's start with the renderer's debug output */
static const teststep_t script[] = {
    {1, 0, 0, 0, 27, 2, 0, 1},
    {45, 0, 0, 0, 0, 0, 0, 0},
    {2, 0, 0, 0, 0, 0, 0, 3},
    {4, 0, 1, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 8
/* DualShock: left stick forward, right stick turn, left stick strafe, stick in the menu */
#define STICK(t, lx, ly, rx, shot) {t, 0, shot, 0, lx, ly, rx, 4}
#define PRESS(b) {2, b, 0, 0, 0, 0, 0, 0}, {6, 0, 0, 0, 0, 0, 0, 0}
static const teststep_t script[] = {
    {1, 0, 0, 0, 1, 2, 0, 1},
    {40, 0, 1, 0, 0, 0, 0, 0},
    STICK(30, 128, 0, 128, 1),
    STICK(20, 128, 128, 255, 1),
    STICK(20, 128, 128, 160, 1),
    STICK(20, 255, 128, 128, 1),
    STICK(20, 128, 70, 128, 1),
    STICK(20, 140, 116, 120, 1),
    PRESS(PADstart),
    STICK(3, 128, 255, 128, 0),
    {6, 0, 0, 0, 0, 0, 0, 0},
    STICK(3, 128, 255, 128, 0),
    {10, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADstart),
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 9
/* SPU envelope check: one voice keyed on with known ADSR settings, ENVX printed every frame */
static const teststep_t script[] = {
    {200, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 10
/* menus: at the title, in MAP01 and in MAP11, with the sprite cache's uploads per frame */
#define PRESS(b) {2, b, 0, 0, 0, 0, 0, 0}, {6, 0, 0, 0, 0, 0, 0, 0}
#define LOOK(t) {t, 0, 1, 0, 0, 0, 0, 0}
static const teststep_t script[] = {
    LOOK(40),
    PRESS(PADstart), LOOK(10), LOOK(10),
    PRESS(PADLdown), PRESS(PADRdown), LOOK(10),
    PRESS(PADLdown), PRESS(PADLdown), PRESS(PADRdown), LOOK(10),
    PRESS(PADRright), PRESS(PADRright), PRESS(PADLdown), PRESS(PADLdown), PRESS(PADRdown), LOOK(10),
    PRESS(PADRright), PRESS(PADstart), LOOK(5),
    {1, 0, 0, 0, 1, 2, 0, 1}, LOOK(40),
    PRESS(PADstart), LOOK(10), LOOK(10),
    PRESS(PADLdown), PRESS(PADRdown), LOOK(10),
    PRESS(PADRright), PRESS(PADRright), PRESS(PADstart), LOOK(5),
    {1, 0, 0, 0, 11, 2, 0, 1}, LOOK(40),
    PRESS(PADstart), LOOK(10), LOOK(10),
    PRESS(PADLdown), PRESS(PADLdown), PRESS(PADRdown), LOOK(10),
    PRESS(PADRright), PRESS(PADstart), LOOK(10),
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 11
/* controller cheats: Select held + up x4 (god), right x4 (arsenal), down x4 (noclip), left x4 (map),
 * Select alone (automap), Select + R1 R1 cross (warp two levels on) */
#define SELHOLD(t) {t, PADselect, 0, 0, 0, 0, 0, 0}
#define SELPRESS(b) {2, PADselect | (b), 0, 0, 0, 0, 0, 0}, SELHOLD(2)
#define RELEASE(t) {t, 0, 0, 0, 0, 0, 0, 0}
static const teststep_t script[] = {
    {1, 0, 0, 0, 1, 2, 0, 1},
    {40, 0, 1, 0, 0, 0, 0, 0},
    SELHOLD(3), SELPRESS(PADLup), SELPRESS(PADLup), SELPRESS(PADLup), SELPRESS(PADLup), RELEASE(4),
    {6, 0, 1, 0, 0, 0, 0, 0},
    SELHOLD(3), SELPRESS(PADLright), SELPRESS(PADLright), SELPRESS(PADLright), SELPRESS(PADLright), RELEASE(4),
    {6, 0, 1, 0, 0, 0, 0, 0},
    SELHOLD(3), SELPRESS(PADLdown), SELPRESS(PADLdown), SELPRESS(PADLdown), SELPRESS(PADLdown), RELEASE(4),
    {6, 0, 1, 0, 0, 0, 0, 0},
    SELHOLD(3), SELPRESS(PADLleft), SELPRESS(PADLleft), SELPRESS(PADLleft), SELPRESS(PADLleft), RELEASE(4),
    SELHOLD(3), RELEASE(4),
    {6, 0, 1, 0, 0, 0, 0, 0},
    SELHOLD(3), RELEASE(4),
    {6, 0, 1, 0, 0, 0, 0, 0},
    SELHOLD(3), SELPRESS(PADR1), SELPRESS(PADR1),
    {3, PADselect, 1, 0, 0, 0, 0, 0},
    SELPRESS(PADRdown), RELEASE(4),
    {60, 0, 1, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 12
/* texture upload mode 1 (POPS): switch it with Select + triangle x4, then the menu and MAP08 */
#define SELHOLD(t) {t, PADselect, 0, 0, 0, 0, 0, 0}
#define SELPRESS(b) {2, PADselect | (b), 0, 0, 0, 0, 0, 0}, SELHOLD(2)
#define RELEASE(t) {t, 0, 0, 0, 0, 0, 0, 0}
#define PRESS(b) {2, b, 0, 0, 0, 0, 0, 0}, {6, 0, 0, 0, 0, 0, 0, 0}
static const teststep_t script[] = {
    {1, 0, 0, 0, 1, 2, 0, 1},
    {40, 0, 1, 0, 0, 0, 0, 0},
    SELHOLD(3), SELPRESS(PADRup), SELPRESS(PADRup), SELPRESS(PADRup), SELPRESS(PADRup), RELEASE(4),
    {10, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADstart), {10, 0, 1, 0, 0, 0, 0, 0}, PRESS(PADstart),
    {30, PADLup, 1, 0, 0, 0, 0, 0},
    {3, 0, 1, 0, 0, 0, 0, 0}, {3, 0, 1, 0, 0, 0, 0, 0}, {3, 0, 1, 0, 0, 0, 0, 0}, {3, 0, 1, 0, 0, 0, 0, 0},
    {1, 0, 0, 0, 8, 2, 0, 1},
    {40, 0, 1, 0, 0, 0, 0, 0},
    {20, PADLup, 1, 0, 0, 0, 0, 0},
    {20, PADLleft, 1, 0, 0, 0, 0, 0},
    {20, PADLup, 1, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 13
/* sprite cache under pressure: MAP03 in god mode, shooting so that the monsters come, turning and
 * walking, then the main menu (its logo and all four items must be drawn) */
#define PRESS(b) {2, b, 0, 0, 0, 0, 0, 0}, {6, 0, 0, 0, 0, 0, 0, 0}
static const teststep_t script[] = {
    {1, 0, 0, 0, 3, 2, 0, 1},
    {40, 0, 1, 0, 0, 0, 0, 0},
    {1, 0, 0, 0, 0, 0, 0, 5},
    {35, PADRleft, 1, 0, 0, 0, 0, 0},
    {35, PADLleft | PADRleft, 1, 0, 0, 0, 0, 0},
    {70, PADRleft, 1, 0, 0, 0, 0, 0},
    {35, PADLright | PADRleft, 1, 0, 0, 0, 0, 0},
    {70, PADLup | PADRleft, 1, 0, 0, 0, 0, 0},
    {35, PADLleft | PADRleft, 1, 0, 0, 0, 0, 0},
    {70, PADRleft, 1, 0, 0, 0, 0, 0},
    {70, PADLup | PADRleft, 1, 0, 0, 0, 0, 0},
    {35, PADLright, 1, 0, 0, 0, 0, 0},
    {70, PADRleft, 1, 0, 0, 0, 0, 0},
    {35, PADLleft | PADRleft, 1, 0, 0, 0, 0, 0},
    {70, PADLup, 1, 0, 0, 0, 0, 0},
    PRESS(PADstart), {10, 0, 1, 0, 0, 0, 0, 0}, {10, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADstart), {20, PADRleft, 1, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 14
/* a level that ends with the memory full: the intermission, the text screen and the next level must
 * still load (MAP06 -> INTER -> FINALE -> MAP07) */
#define PRESS(b) {2, b, 0, 0, 0, 0, 0, 0}, {6, 0, 0, 0, 0, 0, 0, 0}
#define EXITLEVEL {1, 0, 0, 0, 0, 0, 0, 2}
static const teststep_t script[] = {
    {1, 0, 0, 0, 6, 2, 0, 1},
    {40, 0, 1, 0, 0, 0, 0, 0},
    {1, 0, 0, 0, 0, 0, 0, 6},
    {5, 0, 1, 0, 0, 0, 0, 0},
    EXITLEVEL,
    {60, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {40, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {40, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {80, 0, 1, 0, 0, 0, 0, 0},
    PRESS(PADRdown),
    {60, 0, 1, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 15
/* memory under fire on the fullest maps: god mode, every weapon, plasma and BFG held down while
 * turning, so that monsters wake up and the air fills with projectiles; the lowest free zone memory
 * of every map is printed */
#define FIGHT(m) {1, 0, 0, 0, m, 3, 0, 1}, {20, 0, 0, 0, 0, 0, 0, 0}, {1, 0, 0, 0, 0, 0, 0, 7}, \
    {1, 0, 0, 0, 0, 0, 0, 10}, \
    {140, PADRleft | PADLleft, 1, 0, 0, 0, 0, 0}, {140, PADRleft | PADLup, 1, 0, 0, 0, 0, 0}, \
    {1, 0, 0, 0, 0, 0, 0, 8}, {140, PADRleft | PADLright, 1, 0, 0, 0, 0, 0}, \
    {140, PADRleft | PADLup | PADLleft, 1, 0, 0, 0, 0, 0}, {1, 0, 0, 0, 0, 0, 0, 9}
static const teststep_t script[] = {
    FIGHT(14), FIGHT(29), FIGHT(6), FIGHT(25), FIGHT(11), FIGHT(30),
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 16
/* walls that went to half resolution for the second sprite cache page: a picture in front of each */
#define VIEW(x, y, a) {4, 0, 1, 1, x, y, a, 0}
static const teststep_t script[] = {
    {1, 0, 0, 0, 8, 2, 0, 1}, {20, 0, 0, 0, 0, 0, 0, 0},
    VIEW(2080, 2160, 0), VIEW(2392, 4416, 180),
    {1, 0, 0, 0, 13, 2, 0, 1}, {20, 0, 0, 0, 0, 0, 0, 0},
    VIEW(1504, -1472, 0),
    {1, 0, 0, 0, 28, 2, 0, 1}, {20, 0, 0, 0, 0, 0, 0, 0},
    VIEW(-1024, -2392, 90), VIEW(-792, -2472, 0),
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#elif TEST == 2
/* map tour: every level, a few frames from the start position */
#define TOURSTEP(m) {1, 0, 0, 0, m, 2, 0, 1}, {20, 0, 1, 0, 0, 0, 0, 0}, {15, PADLright, 1, 0, 0, 0, 0, 0}
static const teststep_t script[] = {
    TOURSTEP(1), TOURSTEP(2), TOURSTEP(3), TOURSTEP(4), TOURSTEP(5), TOURSTEP(6), TOURSTEP(7), TOURSTEP(8),
    TOURSTEP(9), TOURSTEP(10), TOURSTEP(11), TOURSTEP(12), TOURSTEP(13), TOURSTEP(14), TOURSTEP(15),
    TOURSTEP(16), TOURSTEP(17), TOURSTEP(18), TOURSTEP(19), TOURSTEP(20), TOURSTEP(21), TOURSTEP(22),
    TOURSTEP(23), TOURSTEP(24), TOURSTEP(25), TOURSTEP(26), TOURSTEP(27), TOURSTEP(28), TOURSTEP(29),
    TOURSTEP(30), TOURSTEP(31), TOURSTEP(32),
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#else
static const teststep_t script[] = {
    {1, 0, 0, 0, TEST, 2, 0, 1},
    {40, 0, 1, 0, 0, 0, 0, 0},
    {30, PADLup, 1, 0, 0, 0, 0, 0},
    {30, PADLright, 1, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}
};
#endif

static int step;
static int stepstart = -1;
static int t_minfree = 0x7fffffff;
static int done;
static int frames_in_step;

unsigned long T_ScriptPad(void)
{
    if (done || !script[step].tics) {
        return 0;
    }
    return script[step].pad;
}

/* scripted stick position (raw 0..255) for axis 0 = LX, 1 = LY, 2 = RX, or -1 */
int T_ScriptStick(int axis)
{
    const teststep_t *s = &script[step];
    if (done || !s->tics || s->action != 4) {
        return -1;
    }
    return axis == 0 ? s->x : axis == 1 ? s->y : s->angle;
}

static void T_Warp(int x, int y, int angle)
{
    mobj_t *mo = players[consoleplayer].mo;
    if (!mo) {
        return;
    }
    P_UnsetThingPosition(mo);
    mo->x = x << FRACBITS;
    mo->y = y << FRACBITS;
    mo->momx = mo->momy = mo->momz = 0;
    mo->angle = (angle_t)((angle / 45) * ANG45);
    P_SetThingPosition(mo);
    mo->floorz = mo->subsector->sector->floorheight;
    mo->ceilingz = mo->subsector->sector->ceilingheight;
    mo->z = mo->floorz;
    players[consoleplayer].viewz = mo->z + VIEWHEIGHT;
}

extern int r_stats_polys, r_stats_subsectors, r_stats_sprites;
extern unsigned long mus_ticks;
int I_MusicVoices(void);
extern int r_time_bsp, r_time_flats, r_time_segs, r_time_sprites;
extern int gpu_time_wait, gpu_time_upload, d_time_tics;
extern int r_cnt_cells, r_cnt_fast, r_cnt_slow, r_cnt_verts, r_cnt_cellsize[3], r_cnt_split;
extern int r_ft_gte, r_ft_emit, r_ft_split, r_ft_cell, r_ft_bbox, r_ft_setup;

#if TEST == 9
#define SPUR(a) (*(volatile unsigned short *)(a))
#define SPUV(v, r) SPUR(0x1F801C00 + (v) * 16 + (r) * 2)
static const unsigned short envtests[][2] = {
    {0x11ff, 0x5f2c},       /* the xylophone: key off at frame 4, exponential release shift 12 */
    {0x11ff, 0x5f2c},
    {0x11ff, 0x5f0c},       /* the same with a linear release shift 12 */
};
static void T_EnvTest(void)
{
    static int frame, test = -1;
    int v = 23;
    if (test >= (int)(sizeof(envtests) / sizeof(envtests[0]))) {
        return;
    }
    if (frame % 160 == 0) {
        test++;
        if (test >= (int)(sizeof(envtests) / sizeof(envtests[0]))) {
            printf("TEST_DONE\n");
            return;
        }
        SPUR(0x1F801D8E) = 1 << (v - 16);       /* key off */
        SPUV(v, 0) = 0x1000;
        SPUV(v, 1) = 0x1000;
        SPUV(v, 2) = 0x1000;
        SPUV(v, 3) = 0x1000 >> 3;               /* the silent block at 0x1000 */
        SPUV(v, 4) = envtests[test][0];
        SPUV(v, 5) = envtests[test][1];
        if (test == 1) {
            SPUV(v, 2) = 0x0087;                /* the xylophone's pitch */
        }
        SPUR(0x1F801D8A) = 1 << (v - 16);       /* key on */
        printf("ENV test %d adsr %04x %04x\n", test, envtests[test][0], envtests[test][1]);
    }
    if (frame % 160 == 4) {
        SPUR(0x1F801D8E) = 1 << (v - 16);       /* key off */
    }
    if (frame % 160 < 8 || frame % 10 == 0) {
        printf("ENV test %d frame %d vsync %d envx %04x\n", test, frame % 160, VSync(-1), SPUV(v, 6));
    }
    frame++;
}
#endif

/* called once per displayed frame, after the frame was submitted */
void T_Frame(void)
{
    const teststep_t *s;
#if TEST == 9
    T_EnvTest();
    return;
#endif
#if TEST == 3
    {
        static int nextshot = 35;
        if (gametic >= nextshot && !done) {
            mobj_t *mo = players[consoleplayer].mo;
            nextshot = gametic + 70;
            GPU_DumpScreen();
            {
                extern int sc_stat_uploads, sc_stat_evictions, sc_stat_nospace;
                printf("CACHE tic %d uploads %d evictions %d nospace %d\n", gametic, sc_stat_uploads,
                       sc_stat_evictions, sc_stat_nospace);
                sc_stat_uploads = sc_stat_evictions = sc_stat_nospace = 0;
            }
            printf("SHOT tic %d state %d demo %d map %d pos %d %d hp %d kills %d items %d secret %d mus %d/%lu\n",
                   gametic, gamestate, demoplayback, gamemap, mo && gamestate == 0 ? mo->x >> 16 : 0,
                   mo && gamestate == 0 ? mo->y >> 16 : 0, players[consoleplayer].health,
                   players[consoleplayer].killcount, players[consoleplayer].itemcount,
                   players[consoleplayer].secretcount, I_MusicVoices(), mus_ticks);
            {
                int v, on = 0;
                for (v = 0; v < 8; v++) {
                    if (*(volatile unsigned short *)(0x1F801C0C + v * 16)) {
                        on |= 1 << v;
                    }
                }
                printf("  sfx voices sounding %02x\n", on);
            }
            if (gametic > 35 * 260) {
                printf("TEST_DONE\n");
                done = 1;
            }
        }
        return;
    }
#endif
    if (done) {
        return;
    }
    s = &script[step];
    if (!s->tics) {
        extern int sc_stat_badfetch;
        printf("badfetch %d\n", sc_stat_badfetch);
        printf("TEST_DONE free %d\n", Z_FreeMemory());
        done = 1;
        return;
    }
    if (stepstart < 0) {
        stepstart = gametic;
        frames_in_step = 0;
        r_time_bsp = r_time_flats = r_time_segs = r_time_sprites = 0;
        r_cnt_cells = r_cnt_fast = r_cnt_slow = r_cnt_verts = r_cnt_split = 0;
        r_ft_gte = r_ft_emit = r_ft_split = r_ft_cell = r_ft_bbox = r_ft_setup = 0;
        r_cnt_cellsize[0] = r_cnt_cellsize[1] = r_cnt_cellsize[2] = 0;
        gpu_time_wait = gpu_time_upload = d_time_tics = 0;
        if (s->action == 1) {
            G_DeferedInitNew((skill_t)s->y, 1, s->x);
        } else if (s->action == 2) {
            G_ExitLevel();
        } else if (s->action == 3) {
            extern int r_debugframe;
            r_debugframe = 2;
        } else if (s->action == 5) {
            players[consoleplayer].cheats |= CF_GODMODE;
        } else if (s->action == 6) {
            /* fill the zone like a long fight does: small level blocks until about 12 KB are left */
            int blocks = 0;
            while (Z_FreeMemory() > 12 * 1024) {
                Z_Malloc(2048, PU_LEVEL, NULL);
                blocks++;
            }
            printf("FILL %d blocks, free %d\n", blocks, Z_FreeMemory());
        } else if (s->action == 7 || s->action == 8) {
            /* god mode, every weapon with full ammo; 7: the plasma rifle, 8: the BFG */
            player_t *pl = &players[consoleplayer];
            int w;
            pl->cheats |= CF_GODMODE;
            for (w = 0; w < NUMWEAPONS; w++) {
                pl->weaponowned[w] = true;
            }
            pl->backpack = true;
            for (w = 0; w < NUMAMMO; w++) {
                pl->maxammo[w] = maxammo[w] * 2;
                pl->ammo[w] = pl->maxammo[w];
            }
            pl->pendingweapon = s->action == 7 ? wp_plasma : wp_bfg;
            t_minfree = Z_FreeMemory();
        } else if (s->action == 10) {
            /* a crowd that fires a lot, all around the player and already angry */
            static const mobjtype_t crowd[] = {
                MT_UNDEAD, MT_UNDEAD, MT_UNDEAD, MT_UNDEAD, MT_BABY, MT_BABY, MT_BABY, MT_PAIN, MT_PAIN,
                MT_PAIN, MT_TROOP, MT_TROOP, MT_TROOP, MT_TROOP, MT_HEAD, MT_HEAD, MT_HEAD, MT_FATSO, MT_FATSO,
                MT_KNIGHT, MT_KNIGHT, MT_SHOTGUY, MT_SHOTGUY, MT_CHAINGUY
            };
            mobj_t *pmo = players[consoleplayer].mo;
            int k, spawned = 0;
            for (k = 0; pmo && k < (int)(sizeof(crowd) / sizeof(crowd[0])); k++) {
                int r;
                for (r = 192; r <= 640; r += 64) {
                    angle_t an = (angle_t)(k * (0x100000000ULL / (sizeof(crowd) / sizeof(crowd[0]))) + r * 1000);
                    fixed_t x = pmo->x + FixedMul(r << FRACBITS, finecosine[an >> ANGLETOFINESHIFT]);
                    fixed_t y = pmo->y + FixedMul(r << FRACBITS, finesine[an >> ANGLETOFINESHIFT]);
                    mobj_t *mo = P_SpawnMobj(x, y, ONFLOORZ, crowd[k]);
                    if (!P_CheckPosition(mo, x, y)) {
                        P_RemoveMobj(mo);
                        continue;
                    }
                    mo->target = pmo;
                    mo->flags |= MF_COUNTKILL;
                    P_SetMobjState(mo, mo->info->seestate);
                    spawned++;
                    break;
                }
            }
            printf("CROWD %d spawned, free %d\n", spawned, Z_FreeMemory());
        } else if (s->action == 9) {
            int count = 0;
            thinker_t *th;
            for (th = thinkercap.next; th != &thinkercap; th = th->next) {
                count++;
            }
            printf("MEM map %d lowest free %d now %d thinkers %d kills %d\n", gamemap, t_minfree, Z_FreeMemory(),
                   count, players[consoleplayer].killcount);
        }
        if (s->warp) {
            T_Warp(s->x, s->y, s->angle);
        }
    }
    frames_in_step++;
#if TEST == 15
    {
        int fr = Z_FreeMemory();
        if (fr < t_minfree) {
            t_minfree = fr;
        }
    }
#endif
    {
        extern int r_debugframe;
        if (r_debugframe) {
            r_debugframe--;
        }
    }
    if (gametic - stepstart >= s->tics) {
        if (s->shot) {
            mobj_t *mo = players[consoleplayer].mo;
#if TEST == 11
            {
                player_t *pl = &players[consoleplayer];
                extern boolean automapactive;
                printf("CHEAT step %d map %d cheats %d weapons %d%d%d%d%d%d%d%d%d cards %d%d ammo %d armor %d "
                       "automap %d msg %s\n", step, gamemap, pl->cheats, pl->weaponowned[0], pl->weaponowned[1],
                       pl->weaponowned[2], pl->weaponowned[3], pl->weaponowned[4], pl->weaponowned[5],
                       pl->weaponowned[6], pl->weaponowned[7], pl->weaponowned[8], pl->cards[0], pl->cards[1],
                       pl->ammo[0], pl->armorpoints, automapactive, pl->message ? pl->message : "-");
            }
#endif
#if TEST == 13 || TEST == 6
            {
                extern int sc_stat_uploads, sc_stat_evictions, sc_stat_nospace;
                printf("CACHE step %d menu %d uploads %d evictions %d nospace %d (frames %d) kills %d\n", step,
                       menuactive, sc_stat_uploads, sc_stat_evictions, sc_stat_nospace, frames_in_step,
                       players[consoleplayer].killcount);
                sc_stat_uploads = sc_stat_evictions = sc_stat_nospace = 0;
            }
#endif
#if TEST == 10
            {
                extern int sc_stat_uploads, sc_stat_evictions;
                printf("CACHE step %d menu %d uploads/frame %d evictions %d (frames %d)\n", step, menuactive,
                       frames_in_step ? sc_stat_uploads / frames_in_step : 0, sc_stat_evictions, frames_in_step);
                sc_stat_uploads = sc_stat_evictions = 0;
            }
#endif
            GPU_DumpScreen();
            printf("SHOT step %d tic %d state %d map %d free %d pos %d %d z %d ang %d hp %d polys %d ss %d spr %d fps %d "
                   "mus %d/%lu\n",
                   step, gametic, gamestate, gamemap, Z_FreeMemory(), mo ? mo->x >> 16 : 0, mo ? mo->y >> 16 : 0,
                   players[consoleplayer].viewz >> 16, mo ? (int)(mo->angle >> 24) : 0,
                   players[consoleplayer].health, r_stats_polys, r_stats_subsectors, r_stats_sprites,
                   s->tics > 0 ? (frames_in_step * 35) / s->tics : 0, I_MusicVoices(), mus_ticks);
            if (frames_in_step) {
                printf("  per frame (hsync lines, 263 = 1 field): bsp %d (flats %d segs %d) sprites %d "
                       "gpuwait %d upload %d | tics/frame %d\n",
                       r_time_bsp / frames_in_step, r_time_flats / frames_in_step, r_time_segs / frames_in_step,
                       r_time_sprites / frames_in_step, gpu_time_wait / frames_in_step,
                       gpu_time_upload / frames_in_step, d_time_tics / frames_in_step);
                printf("  split %d cells %d fast %d slow %d verts %d sizes %d/%d/%d\n", r_cnt_split / frames_in_step,
                       r_cnt_cells / frames_in_step,
                       r_cnt_fast / frames_in_step, r_cnt_slow / frames_in_step, r_cnt_verts / frames_in_step,
                       r_cnt_cellsize[0] / frames_in_step, r_cnt_cellsize[1] / frames_in_step,
                       r_cnt_cellsize[2] / frames_in_step);
                printf("  us/frame: drawflats %d (cells %d: gte %d emit %d) split %d bbox %d\n",
                       (r_ft_setup / frames_in_step) * 236 / 1000, (r_ft_cell / frames_in_step) * 236 / 1000,
                       (r_ft_gte / frames_in_step) * 236 / 1000, (r_ft_emit / frames_in_step) * 236 / 1000,
                       (r_ft_split / frames_in_step) * 236 / 1000, (r_ft_bbox / frames_in_step) * 236 / 1000);
            }
        }
        step++;
        stepstart = -1;
    }
}
#endif
