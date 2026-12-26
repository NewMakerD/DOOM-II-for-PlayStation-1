/* i_sound.c - sound effects on the SPU (and the music player hooks)
 *
 * Voices 0..7 play sound effects; voices 8..23 belong to the music player (i_music.c).
 * The ADPCM samples are uploaded with their pack: sounds every level needs with COMMON, the
 * monster sounds with each level (or with the cast pack).
 */
#include "doomdef.h"
#include "doomstat.h"
#include "i_system.h"
#include "i_sound.h"
#include "w_wad.h"
#include "sounds.h"
#include "psx.h"
#include <libspu.h>

#define SFX_VOICES 8

static const dsfx_t *common_sfx;
static const dsfx_t *level_sfx;
static int voice_end[SFX_VOICES];
static int voice_sfx[SFX_VOICES];
static int sound_ready;

void I_MusicInit(void);
void I_SfxKeyOn(int voice);
void I_SfxKeyOff(unsigned short mask);
void I_MusicUpdate(void);

void I_InitSound(void)
{
    SpuCommonAttr common;
    int i;

    SpuInit();
    common.mask = SPU_COMMON_MVOLL | SPU_COMMON_MVOLR;
    common.mvol.left = 0x3fff;
    common.mvol.right = 0x3fff;
    SpuSetCommonAttr(&common);
    SpuSetTransferMode(SpuTransByDMA);
    /* a silent ADPCM block at 0x1000: idle voices point here */
    {
        static unsigned char silence[64];
        memset(silence, 0, sizeof(silence));
        silence[1] = 0x07;          /* loop start + loop end + repeat: loops on silence */
        SpuSetTransferStartAddr(0x1000);
        SpuWrite(silence, 64);
        SpuIsTransferCompleted(SPU_TRANSFER_WAIT);
    }
    for (i = 0; i < SFX_VOICES; i++) {
        voice_end[i] = 0;
        voice_sfx[i] = 0;
    }
    sound_ready = 1;
    I_MusicInit();
}

void I_SoundSetTables(void)
{
    common_sfx = (const dsfx_t *)W_PackEntry(PACK_COMMON, "SFXTAB", NULL);
}

void I_SoundLevelTable(const dsfx_t *table)
{
    level_sfx = table;
}

static const dsfx_t *SfxEntry(int id)
{
    if (id <= 0 || id >= NUMSFX) {
        return NULL;
    }
    if (level_sfx && level_sfx[id].addr) {
        return &level_sfx[id];
    }
    if (common_sfx && common_sfx[id].addr) {
        return &common_sfx[id];
    }
    return NULL;
}

void I_SetChannels(void)
{
}

int I_GetSfxLumpNum(sfxinfo_t *sfx)
{
    return 0;
}

static void SetVoice(int voice, const dsfx_t *s, int vol, int sep)
{
    SpuVoiceAttr attr;
    int left, right;

    if (vol < 0) {
        vol = 0;
    }
    if (vol > 15) {
        vol = 15;
    }
    sep += 1;
    left = vol - ((vol * sep * sep) >> 16);
    right = vol - ((vol * (257 - sep) * (257 - sep)) >> 16);
    if (left < 0) {
        left = 0;
    }
    if (right < 0) {
        right = 0;
    }
    attr.voice = 1 << voice;
    attr.mask = SPU_VOICE_VOLL | SPU_VOICE_VOLR;
    attr.volume.left = (0x3fff * left) / 15;
    attr.volume.right = (0x3fff * right) / 15;
    if (s) {
        attr.mask |= SPU_VOICE_PITCH | SPU_VOICE_WDSA | SPU_VOICE_ADSR_AMODE | SPU_VOICE_ADSR_SMODE |
                     SPU_VOICE_ADSR_RMODE | SPU_VOICE_ADSR_AR | SPU_VOICE_ADSR_DR | SPU_VOICE_ADSR_SR |
                     SPU_VOICE_ADSR_RR | SPU_VOICE_ADSR_SL;
        attr.pitch = s->pitch;
        attr.addr = s->addr;
        attr.a_mode = SPU_VOICE_LINEARIncN;
        attr.s_mode = SPU_VOICE_LINEARIncN;
        attr.r_mode = SPU_VOICE_LINEARDecN;
        attr.ar = 0x0;
        attr.dr = 0x0;
        attr.sr = 0x0;
        attr.rr = 0x0;
        attr.sl = 0xf;
    }
    SpuSetVoiceAttr(&attr);
}

/* id's s_sound picks the channel; vol 0..15, sep 0..255 (128 = centre) */
int I_StartSound(int id, int vol, int sep, int pitch, int priority)
{
    const dsfx_t *s;
    int voice, i, now = I_GetTime();

    if (!sound_ready) {
        return -1;
    }
    s = SfxEntry(id);
    if (!s) {
        return -1;
    }
    /* a free voice, else the one that ends first */
    voice = 0;
    for (i = 0; i < SFX_VOICES; i++) {
        if (voice_end[i] <= now) {
            voice = i;
            break;
        }
        if (voice_end[i] < voice_end[voice]) {
            voice = i;
        }
    }
    /* a playing voice restarts at the key on: no key off first (see I_SfxKeyOn) */
    SetVoice(voice, s, vol, sep);
    I_SfxKeyOn(voice);
    voice_end[voice] = now + s->tics + 1;
    voice_sfx[voice] = id;
    return voice;
}

void I_StopSound(int handle)
{
    if (handle < 0 || handle >= SFX_VOICES) {
        return;
    }
    I_SfxKeyOff(1 << handle);
    voice_end[handle] = 0;
}

int I_SoundIsPlaying(int handle)
{
    if (handle < 0 || handle >= SFX_VOICES) {
        return 0;
    }
    return voice_end[handle] > I_GetTime();
}

void I_UpdateSoundParams(int handle, int vol, int sep, int pitch)
{
    if (handle < 0 || handle >= SFX_VOICES || voice_end[handle] <= I_GetTime()) {
        return;
    }
    SetVoice(handle, NULL, vol, sep);
}

void I_StopAllSounds(void)
{
    int i;
    for (i = 0; i < SFX_VOICES; i++) {
        voice_end[i] = 0;
    }
    if (sound_ready) {
        I_SfxKeyOff((1 << SFX_VOICES) - 1);
    }
}

void I_UpdateSound(void)
{
    I_MusicUpdate();
}

void I_SubmitSound(void)
{
}

void I_ShutdownSound(void)
{
}
