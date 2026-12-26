/* i_video.c - frame presentation, palette effects and the controller */
#include "doomdef.h"
#include "doomstat.h"
#include "d_event.h"
#include "d_main.h"
#include "i_system.h"
#include "i_video.h"
#include "v_video.h"
#include "w_wad.h"
#include "z_zone.h"
#include "psx.h"
#include "m_card.h"
#include <libapi.h>

extern int messageToPrint;
extern boolean messageNeedsInput;

static int palette_index;

void I_InitGraphics(void)
{
    GPU_Init();
}

void I_ShutdownGraphics(void)
{
}

/* the 14 PLAYPAL palettes: lump base pointer + 768 * index */
void I_SetPalette(byte *palette)
{
    static byte *base;
    int lump;
    if (!base) {
        lump = W_CheckNumForName("PLAYPAL");
        base = lump >= 0 ? (byte *)W_CacheLumpNum(lump, PU_STATIC) : NULL;
    }
    if (!base || palette < base) {
        palette_index = 0;
        return;
    }
    palette_index = (palette - base) / 768;
    if (palette_index > 13) {
        palette_index = 0;
    }
}

/* Doom's palette shifts blend every colour towards red / gold / green: approximated with a
 * subtractive and an additive full screen rectangle */
void I_DrawPaletteTint(void)
{
    int f, r, g, b;
    if (!palette_index) {
        return;
    }
    if (palette_index <= 8) {
        f = (palette_index * 256) / 9;
        r = 255;
        g = 0;
        b = 0;
    } else if (palette_index <= 12) {
        f = (palette_index - 8) * 32;
        r = 217;
        g = 186;
        b = 67;
    } else {
        f = 32;
        r = 0;
        g = 255;
        b = 0;
    }
    V_Shade(0, 0, SCREENW, SCREENH, ((255 - r) * f) >> 9, ((255 - g) * f) >> 9, ((255 - b) * f) >> 9, 2);
    V_Shade(0, 0, SCREENW, SCREENH, (r * f) >> 8, (g * f) >> 8, (b * f) >> 8, 1);
}

void I_UpdateNoBlit(void)
{
}

void I_FinishUpdate(void)
{
    GPU_EndFrame();
}

void I_WaitVBLs(int count)
{
    VSync(count);
}

void I_ReadScreen(byte *scr)
{
}

/* ------------------------------------------------------------------ controller */
/* The BIOS controller driver (InitPAD / StartPAD) fills a buffer with each controller's whole
 * answer, so the sticks of a DualShock in analog mode (ANALOG light on) can be read without libpad.
 * libpad is not used: its own port driver and the DualShock configuration commands it sends hang
 * POPS (the PS2's PS1 emulator). In analog mode the left stick moves and strafes and the right
 * stick turns, on top of the usual button mapping. */
#define NUMBUTTONS 14

#define PAD_TYPE_ANALOG     7       /* DualShock / SCPH-1180 in analog mode */
#define PAD_TYPE_JOYSTICK   5       /* analog joystick (SCPH-1110) */
#define STICK_DEAD          28      /* centre dead zone, of 128 */
#define STICK_FULL          118     /* deflection that counts as full */
#define STICK_MENU          64      /* deflection that works as a direction button in menus */

/* Options > "Mouse Sensitivity" (0..9, default 5) sets the turning speed of the right stick:
 * angleturn per tic at full deflection, 320 (61 degrees/s) .. 1130 (217 degrees/s) */
extern int mouseSensitivity;
#define STICK_TURN_MAX(s)   (320 + 90 * (s))

typedef struct {
    unsigned long mask;
    int sent;
} padbuttonmap_t;

static padbuttonmap_t buttons[NUMBUTTONS] = {
    {PADLup, 0}, {PADLdown, 0}, {PADLleft, 0}, {PADLright, 0},
    {PADRdown, 0}, {PADRleft, 0}, {PADRright, 0}, {PADRup, 0},
    {PADL1, 0}, {PADR1, 0}, {PADL2, 0}, {PADR2, 0},
    {PADstart, 0}, {PADselect, 0}
};
static unsigned char padbuf[2][34];
static int pad_ready;
static int pad_frames;

/* Select in a level: alone it opens the automap when released; held, the other buttons are
 * collected as a cheat code (ST_PadCheat) instead of being played */
#define SELECT_INDEX 13
#define MAXCHEATSEQ 12
static int sel_held, sel_used;
static unsigned char cheatseq[MAXCHEATSEQ];
static int cheatlen;
int ST_PadCheat(const unsigned char *seq, int len);

static void I_CheatPress(int code)
{
    int r;
    if (cheatlen >= MAXCHEATSEQ) {
        cheatlen = 0;
    }
    cheatseq[cheatlen++] = code;
    r = ST_PadCheat(cheatseq, cheatlen);
    if (r == 2 && cheatlen > 1) {
        /* not a code: this press may start the next one */
        cheatseq[0] = code;
        cheatlen = 1;
        r = ST_PadCheat(cheatseq, cheatlen);
    }
    if (r != 0) {
        cheatlen = 0;
    }
}

static void I_PostKey(int type, int key)
{
    event_t ev;
    ev.type = type;
    ev.data1 = key;
    ev.data2 = ev.data3 = 0;
    D_PostEvent(&ev);
}

/* analog movement for G_BuildTiccmd, refreshed every tic */
int pad_forward, pad_side, pad_turn;

static int MapButton(unsigned long mask)
{
    if (messageToPrint && messageNeedsInput) {
        switch (mask) {
        case PADRdown:
            return 'y';
        case PADRright:
        case PADRup:
            return 'n';
        case PADstart:
            return KEY_ESCAPE;
        default:
            return 0;
        }
    }
    if (menuactive) {
        switch (mask) {
        case PADLup:
            return KEY_UPARROW;
        case PADLdown:
            return KEY_DOWNARROW;
        case PADLleft:
            return KEY_LEFTARROW;
        case PADLright:
            return KEY_RIGHTARROW;
        case PADRdown:
        case PADRleft:
            return KEY_ENTER;
        case PADRright:
        case PADRup:
            return KEY_BACKSPACE;
        case PADstart:
        case PADselect:
            return KEY_ESCAPE;
        default:
            return 0;
        }
    }
    switch (mask) {
    case PADLup:
        return KEY_UPARROW;
    case PADLdown:
        return KEY_DOWNARROW;
    case PADLleft:
        return KEY_LEFTARROW;
    case PADLright:
        return KEY_RIGHTARROW;
    case PADRdown:
        return ' ';
    case PADRleft:
        return KEY_RCTRL;
    case PADR2:
        return automapactive ? '=' : KEY_RCTRL;
    case PADRright:
        return KEY_RSHIFT;
    case PADL1:
        return ',';
    case PADR1:
        return '.';
    case PADRup:
        return KEY_NEXTWEAPON;
    case PADL2:
        return automapactive ? '-' : KEY_PREVWEAPON;
    case PADstart:
        return KEY_ESCAPE;
    case PADselect:
        return KEY_TAB;
    }
    return 0;
}

static void I_InitPad(void)
{
    padbuf[0][0] = padbuf[1][0] = 0xff;
    InitPAD((char *)padbuf[0], 34, (char *)padbuf[1], 34);
    StartPAD();
    ChangeClearPAD(0);          /* leave the vertical blank interrupt to VSync() and the music */
    M_CardInit();               /* MemCardInit(1): the card shares the BIOS controller driver */
    pad_ready = 1;
}

/* stick axis 0..255 -> -256..256 with a dead zone in the centre */
static int I_StickAxis(int raw)
{
    int d = raw - 128;
    int neg = d < 0;

    if (neg) {
        d = -d;
    }
    if (d <= STICK_DEAD) {
        return 0;
    }
    d = ((d - STICK_DEAD) << 8) / (STICK_FULL - STICK_DEAD);
    if (d > 256) {
        d = 256;
    }
    return neg ? -d : d;
}

/* response curves on 0..256: half linear + half square for moving, mostly cube for turning */
static int I_MoveCurve(int d)
{
    return (d + ((d * d) >> 8)) >> 1;
}

static int I_TurnCurve(int d)
{
    int d2 = (d * d) >> 8;
    return (d2 + 3 * ((d2 * d) >> 8)) >> 2;
}

static void I_StickMovement(int lx, int ly, int rx)
{
    int ax = I_StickAxis(lx);
    int ay = I_StickAxis(ly);
    int at = I_StickAxis(rx);
    int sens = mouseSensitivity < 0 ? 0 : (mouseSensitivity > 9 ? 9 : mouseSensitivity);
    int c;

    /* full deflection = running speed (forwardmove[1] = 50, sidemove[1] = 40), gentle near the centre */
    c = I_MoveCurve(ay < 0 ? -ay : ay);
    pad_forward = ay < 0 ? (c * 50) >> 8 : -((c * 50) >> 8);
    c = I_MoveCurve(ax < 0 ? -ax : ax);
    pad_side = ax < 0 ? -((c * 40) >> 8) : (c * 40) >> 8;
    /* turning: slow for aiming, the full speed only at the edge (right = negative angleturn) */
    c = I_TurnCurve(at < 0 ? -at : at);
    pad_turn = (c * STICK_TURN_MAX(sens)) >> 8;
    if (at > 0) {
        pad_turn = -pad_turn;
    }
}

void I_ReadPad(void)
{
    unsigned long pad = 0;
    unsigned char *rx = padbuf[0];
    int i, type = 0;
    int lx = 128, ly = 128, rsx = 128, analog = 0;

    if (!pad_ready) {
        I_InitPad();
    }
    pad_frames++;

    if (rx[0] == 0) {           /* the last exchange with port 1 succeeded */
        type = rx[1] >> 4;
        pad = ~((rx[2] << 8) | rx[3]) & 0xffff;
        if (type == PAD_TYPE_ANALOG || type == PAD_TYPE_JOYSTICK) {
            rsx = rx[4];
            lx = rx[6];
            ly = rx[7];
            analog = 1;
        }
    }
#ifdef TEST
    {
        static int lasttype = -1, laststatus = -1;
        unsigned long T_ScriptPad(void);
        int T_ScriptStick(int axis);

        if (type != lasttype || rx[0] != laststatus) {
            printf("PAD frame %d status %02x type %d buf %02x %02x %02x%02x %02x %02x %02x %02x\n",
                   pad_frames, rx[0], type, rx[0], rx[1], rx[2], rx[3], rx[4], rx[5], rx[6], rx[7]);
            lasttype = type;
            laststatus = rx[0];
        }
        pad = T_ScriptPad();
        if (T_ScriptStick(0) >= 0) {
            lx = T_ScriptStick(0);
            ly = T_ScriptStick(1);
            rsx = T_ScriptStick(2);
            analog = 1;
        } else {
            lx = ly = rsx = 128;
        }
    }
#endif

    pad_forward = pad_side = pad_turn = 0;
    if (analog) {
        if (menuactive || (messageToPrint && messageNeedsInput)) {
            /* the left stick works as the direction buttons in menus */
            if (ly < 128 - STICK_MENU) {
                pad |= PADLup;
            } else if (ly > 128 + STICK_MENU) {
                pad |= PADLdown;
            }
            if (lx < 128 - STICK_MENU) {
                pad |= PADLleft;
            } else if (lx > 128 + STICK_MENU) {
                pad |= PADLright;
            }
        } else {
            I_StickMovement(lx, ly, rsx);
        }
    }

    if (sel_held) {
        pad_forward = pad_side = pad_turn = 0;  /* entering a code, not moving */
    }
    for (i = 0; i < NUMBUTTONS; i++) {
        padbuttonmap_t *b = &buttons[i];
        int down = (pad & b->mask) != 0;
        if (i == SELECT_INDEX) {
            if (down && !b->sent && gamestate == GS_LEVEL && !menuactive && !messageToPrint) {
                sel_held = 1;
                sel_used = 0;
                cheatlen = 0;
                b->sent = -1;
                continue;
            }
            if (!down && sel_held) {
                if (!sel_used) {
                    I_PostKey(ev_keydown, KEY_TAB);
                    I_PostKey(ev_keyup, KEY_TAB);
                }
                sel_held = 0;
                b->sent = 0;
                continue;
            }
        }
        if (down && !b->sent) {
            int key;
            if (sel_held) {
                sel_used = 1;
                b->sent = -1;
                I_CheatPress(i);
                continue;
            }
            key = MapButton(b->mask);
            b->sent = key ? key : -1;
            if (key) {
                I_PostKey(ev_keydown, key);
            }
        } else if (!down && b->sent) {
            if (b->sent > 0) {
                I_PostKey(ev_keyup, b->sent);
            }
            b->sent = 0;
        }
    }
}

void I_StartFrame(void)
{
    I_ReadPad();
}

void I_StartTic(void)
{
    I_ReadPad();
}
