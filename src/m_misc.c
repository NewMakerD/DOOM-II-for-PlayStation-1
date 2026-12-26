/* m_misc.c - settings (no config file on the PlayStation; saving goes to the memory card) */
#include "doomdef.h"
#include "doomstat.h"
#include "dstrings.h"
#include "d_englsh.h"
#include "m_argv.h"
#include "m_misc.h"
#include "s_sound.h"
#include "v_video.h"
#include "hu_stuff.h"
#include "i_system.h"

int usemouse;
int usejoystick;

extern int key_right, key_left, key_up, key_down;
extern int key_strafeleft, key_straferight;
extern int key_fire, key_use, key_strafe, key_speed;
extern int mousebfire, mousebstrafe, mousebforward;
extern int joybfire, joybstrafe, joybuse, joybspeed;
extern int mouseSensitivity, showMessages, detailLevel, screenblocks;
extern int numChannels;
extern char *chat_macros[];

void M_LoadDefaults(void)
{
    mouseSensitivity = 5;
    snd_SfxVolume = 12;
    snd_MusicVolume = 10;
    showMessages = 1;
    key_right = KEY_RIGHTARROW;
    key_left = KEY_LEFTARROW;
    key_up = KEY_UPARROW;
    key_down = KEY_DOWNARROW;
    key_strafeleft = ',';
    key_straferight = '.';
    key_fire = KEY_RCTRL;
    key_use = ' ';
    key_strafe = KEY_RALT;
    key_speed = KEY_RSHIFT;
    usemouse = 0;
    mousebfire = 0;
    mousebstrafe = 1;
    mousebforward = 2;
    usejoystick = 0;
    joybfire = 0;
    joybstrafe = 1;
    joybuse = 3;
    joybspeed = 2;
    screenblocks = 10;
    detailLevel = 0;
    numChannels = 8;
    usegamma = 0;
    chat_macros[0] = HUSTR_CHATMACRO0;
    chat_macros[1] = HUSTR_CHATMACRO1;
    chat_macros[2] = HUSTR_CHATMACRO2;
    chat_macros[3] = HUSTR_CHATMACRO3;
    chat_macros[4] = HUSTR_CHATMACRO4;
    chat_macros[5] = HUSTR_CHATMACRO5;
    chat_macros[6] = HUSTR_CHATMACRO6;
    chat_macros[7] = HUSTR_CHATMACRO7;
    chat_macros[8] = HUSTR_CHATMACRO8;
    chat_macros[9] = HUSTR_CHATMACRO9;
}

void M_SaveDefaults(void)
{
}

boolean M_WriteFile(char const *name, void *source, int length)
{
    return false;
}

int M_ReadFile(char const *name, byte **buffer)
{
    return -1;
}

void M_ScreenShot(void)
{
}

int M_DrawText(int x, int y, boolean direct, char *string)
{
    return x;
}
