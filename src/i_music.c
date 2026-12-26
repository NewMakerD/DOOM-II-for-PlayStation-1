/* i_music.c - MUS songs as General MIDI on SPU voices 8..23, sequenced in the vertical blank interrupt
 *
 * A song's instruments come with its pack (tools/gmmusic.py): a "B_xxxxxx" table in RAM and ADPCM
 * samples in SPU RAM, converted from a General MIDI SoundFont for exactly the notes the song plays.
 * MUS channel 15 is the drum kit, the other channels play their GM program; a program's notes are
 * split over a few key regions, each with its sample, tuning, gain, pan and SPU ADSR envelope.
 * Note velocity, channel volume and expression follow the GM curves (amplitude proportional to their
 * squares), pitch bends span two semitones, the sustain pedal holds notes. Drum sounds play to their
 * end; an exclusive class (the hi-hats) cuts the previous sound of the class.
 *
 * The events run at 140 Hz from the vertical blank interrupt and the SPU voice registers are
 * written directly; voices 0..7 belong to the sound effects (i_sound.c, through libspu).
 */
#include "doomdef.h"
#include "doomstat.h"
#include "i_system.h"
#include "i_sound.h"
#include "w_wad.h"
#include "psx.h"

#define MUS_VOICE0  8
#define MUS_VOICES  16
#define MUS_LEVEL   0x3000          /* SPU volume of a full scale sample at full velocity and volume */

#define SPU_REG(a)      (*(volatile unsigned short *)(a))
#define SPU_VOICE(v, r) SPU_REG(0x1F801C00 + (v) * 16 + (r) * 2)
#define SPU_KON0        SPU_REG(0x1F801D88)
#define SPU_KON1        SPU_REG(0x1F801D8A)
#define SPU_KOFF0       SPU_REG(0x1F801D8C)
#define SPU_KOFF1       SPU_REG(0x1F801D8E)

#define ZF_DRUM     0x01            /* one shot: note off is ignored */
#define ZF_SCALED   0x02            /* pitch follows the key by `scale` percent around rootkey */

typedef struct {
    char magic[4];                  /* "MUSG" */
    unsigned short numzones, numregions;
    unsigned short progstart[129];  /* regions of program p: progstart[p] .. progstart[p + 1] - 1 */
    unsigned short songgain;        /* loudness correction of the song, 0x1000 = 1.0 */
    short drumzone[128];            /* zone of a drum note, -1: none */
} gmbank_t;

typedef struct {
    unsigned char keylo, keyhi;
    unsigned short zone;
} gmregion_t;

typedef struct {
    unsigned long addr;             /* SPU byte address of the sample */
    short ref32;                    /* note (1/32 semitones) heard at pitch 0x1000 */
    unsigned short gain;            /* 0x1000 = 1.0 */
    unsigned short adsr1, adsr2;    /* SPU envelope */
    signed char pan;                /* -64..63 */
    unsigned char flags;
    unsigned char excl;             /* exclusive class, 0: none */
    unsigned char rootkey;
    unsigned char scale;            /* pitch tracking in percent (ZF_SCALED) */
    unsigned char pad0;
    unsigned short pad1;
} gmzone_t;

typedef struct {
    int program, volume, pan, expression, velocity, bend, hold;
} muschannel_t;

typedef struct {
    int active;                     /* 0 free, 1 key down, 2 released */
    int channel, note;
    int note32;
    int velocity;
    int sustained;                  /* released while the pedal was down */
    const gmzone_t *z;
    unsigned long start;
} musvoice_t;

static const unsigned short pitchtab[384] = {
    4096, 4103, 4111, 4118, 4126, 4133, 4141, 4148, 4156, 4163, 4171, 4178,
    4186, 4193, 4201, 4208, 4216, 4224, 4231, 4239, 4247, 4254, 4262, 4270,
    4277, 4285, 4293, 4301, 4308, 4316, 4324, 4332, 4340, 4347, 4355, 4363,
    4371, 4379, 4387, 4395, 4403, 4411, 4419, 4427, 4435, 4443, 4451, 4459,
    4467, 4475, 4483, 4491, 4499, 4507, 4515, 4524, 4532, 4540, 4548, 4556,
    4565, 4573, 4581, 4589, 4598, 4606, 4614, 4623, 4631, 4639, 4648, 4656,
    4664, 4673, 4681, 4690, 4698, 4707, 4715, 4724, 4732, 4741, 4749, 4758,
    4767, 4775, 4784, 4792, 4801, 4810, 4819, 4827, 4836, 4845, 4853, 4862,
    4871, 4880, 4889, 4897, 4906, 4915, 4924, 4933, 4942, 4951, 4960, 4969,
    4978, 4987, 4996, 5005, 5014, 5023, 5032, 5041, 5050, 5059, 5068, 5077,
    5087, 5096, 5105, 5114, 5124, 5133, 5142, 5151, 5161, 5170, 5179, 5189,
    5198, 5207, 5217, 5226, 5236, 5245, 5255, 5264, 5274, 5283, 5293, 5302,
    5312, 5321, 5331, 5341, 5350, 5360, 5370, 5379, 5389, 5399, 5409, 5418,
    5428, 5438, 5448, 5458, 5468, 5477, 5487, 5497, 5507, 5517, 5527, 5537,
    5547, 5557, 5567, 5577, 5587, 5597, 5607, 5618, 5628, 5638, 5648, 5658,
    5668, 5679, 5689, 5699, 5710, 5720, 5730, 5741, 5751, 5761, 5772, 5782,
    5793, 5803, 5814, 5824, 5835, 5845, 5856, 5866, 5877, 5887, 5898, 5909,
    5919, 5930, 5941, 5952, 5962, 5973, 5984, 5995, 6006, 6016, 6027, 6038,
    6049, 6060, 6071, 6082, 6093, 6104, 6115, 6126, 6137, 6148, 6159, 6170,
    6182, 6193, 6204, 6215, 6226, 6238, 6249, 6260, 6271, 6283, 6294, 6306,
    6317, 6328, 6340, 6351, 6363, 6374, 6386, 6397, 6409, 6420, 6432, 6444,
    6455, 6467, 6479, 6490, 6502, 6514, 6526, 6537, 6549, 6561, 6573, 6585,
    6597, 6608, 6620, 6632, 6644, 6656, 6668, 6680, 6693, 6705, 6717, 6729,
    6741, 6753, 6765, 6778, 6790, 6802, 6814, 6827, 6839, 6851, 6864, 6876,
    6889, 6901, 6914, 6926, 6939, 6951, 6964, 6976, 6989, 7001, 7014, 7027,
    7039, 7052, 7065, 7078, 7090, 7103, 7116, 7129, 7142, 7155, 7168, 7181,
    7194, 7207, 7220, 7233, 7246, 7259, 7272, 7285, 7298, 7311, 7325, 7338,
    7351, 7364, 7378, 7391, 7404, 7418, 7431, 7445, 7458, 7472, 7485, 7499,
    7512, 7526, 7539, 7553, 7567, 7580, 7594, 7608, 7621, 7635, 7649, 7663,
    7677, 7690, 7704, 7718, 7732, 7746, 7760, 7774, 7788, 7802, 7816, 7831,
    7845, 7859, 7873, 7887, 7902, 7916, 7930, 7944, 7959, 7973, 7988, 8002,
    8016, 8031, 8045, 8060, 8075, 8089, 8104, 8118, 8133, 8148, 8162, 8177,
};

static unsigned short sqtab[128];   /* (i / 127)^2 in 1/32768 */

static const unsigned char *mus_score, *mus_pos, *mus_end;
static const unsigned char *mus_pending;
static const gmbank_t *mus_bank;
static const gmregion_t *mus_regions;
static const gmzone_t *mus_zones;
static volatile int mus_state;      /* 0 stopped, 1 playing, 2 paused */
static int mus_looping;
static int mus_delay;
static int mus_acc;
unsigned long mus_ticks;
static int mus_volume = 8;          /* 0..15 */
static int mus_installed;
static muschannel_t mus_ch[16];
static musvoice_t mus_v[MUS_VOICES];
static unsigned short kon[2], koff[2];
/* key on/off requests of the sound effects (voices 0..7), written by the game, flushed in the
 * vertical blank together with the music's: one write per register and frame, never a key off and
 * a key on of the same voice in a row (POPS, the PS2's PS1 emulator, loses such pairs) */
static volatile unsigned short sfx_kon, sfx_koff;

long EnterCriticalSection(void);
void ExitCriticalSection(void);

void I_SfxKeyOn(int voice)
{
    unsigned short m = 1 << voice;
    EnterCriticalSection();
    sfx_kon |= m;
    sfx_koff &= ~m;
    ExitCriticalSection();
}

void I_SfxKeyOff(unsigned short mask)
{
    EnterCriticalSection();
    sfx_koff |= mask;
    sfx_kon &= ~mask;
    ExitCriticalSection();
}

static void Mus_KeyOn(int i)
{
    int v = MUS_VOICE0 + i;
    kon[v >> 4] |= 1 << (v & 15);
    koff[v >> 4] &= ~(1 << (v & 15));
}

static void Mus_KeyOff(int i)
{
    int v = MUS_VOICE0 + i;
    koff[v >> 4] |= 1 << (v & 15);
    kon[v >> 4] &= ~(1 << (v & 15));
}

static void Mus_FlushKeys(void)
{
    if (koff[0]) {
        SPU_KOFF0 = koff[0];
    }
    if (koff[1]) {
        SPU_KOFF1 = koff[1];
    }
    if (kon[0]) {
        SPU_KON0 = kon[0];
    }
    if (kon[1]) {
        SPU_KON1 = kon[1];
    }
    kon[0] = kon[1] = koff[0] = koff[1] = 0;
}

static int Mus_Pitch(int note32, int ref32)
{
    int d = note32 - ref32, oct, p;
    if (d >= 0) {
        oct = d / 384;
    } else {
        oct = -((-d + 383) / 384);
    }
    p = pitchtab[d - oct * 384];
    if (oct > 0) {
        if (oct > 2) {
            return 0x3fff;
        }
        p <<= oct;
    } else if (oct < 0) {
        if (oct < -12) {
            return 0;
        }
        p >>= -oct;
    }
    return p > 0x3fff ? 0x3fff : p;
}

static void Mus_SetPitch(musvoice_t *v)
{
    int i = v - mus_v;
    SPU_VOICE(MUS_VOICE0 + i, 2) = Mus_Pitch(v->note32 + mus_ch[v->channel].bend, v->z->ref32);
}

static void Mus_SetVolume(musvoice_t *v)
{
    int i = v - mus_v, pan, left, right;
    unsigned long vol;
    muschannel_t *ch = &mus_ch[v->channel];

    if (!mus_bank) {
        return;
    }
    vol = ((unsigned long)sqtab[v->velocity] * sqtab[ch->volume]) >> 15;
    vol = (vol * sqtab[ch->expression]) >> 15;                         /* 1/32768 */
    vol = (vol * v->z->gain) >> 12;
    if (vol > 65535) {
        vol = 65535;
    }
    vol = (vol * mus_bank->songgain) >> 12;
    if (vol > 65535) {
        vol = 65535;
    }
    vol = (vol * MUS_LEVEL) >> 15;
    vol = (vol * mus_volume) / 15;
    if (vol > 0x3fff) {
        vol = 0x3fff;
    }
    pan = ch->pan - 64 + v->z->pan;
    if (pan < -64) {
        pan = -64;
    } else if (pan > 63) {
        pan = 63;
    }
    left = pan <= 0 ? 128 : (64 - pan) * 2;
    right = pan >= 0 ? 128 : (64 + pan) * 2;
    SPU_VOICE(MUS_VOICE0 + i, 0) = (vol * left) >> 7;
    SPU_VOICE(MUS_VOICE0 + i, 1) = (vol * right) >> 7;
}

/* a free voice, else the oldest released one, else the oldest drum, else the oldest note */
static musvoice_t *Mus_Alloc(void)
{
    int i, best = -1, pass;
    unsigned long age;
    for (i = 0; i < MUS_VOICES; i++) {
        if (!mus_v[i].active) {
            return &mus_v[i];
        }
    }
    for (pass = 0; pass < 3 && best < 0; pass++) {
        age = 0xffffffff;
        for (i = 0; i < MUS_VOICES; i++) {
            musvoice_t *v = &mus_v[i];
            if (pass == 0 && v->active != 2) {
                continue;
            }
            if (pass == 1 && !(v->z->flags & ZF_DRUM)) {
                continue;
            }
            if (v->start < age) {
                age = v->start;
                best = i;
            }
        }
    }
    return &mus_v[best];
}

static void Mus_Release(musvoice_t *v)
{
    v->active = 2;
    v->sustained = 0;
    Mus_KeyOff(v - mus_v);
}

/* stop a voice within a few milliseconds (exclusive classes, all sounds off) */
static void Mus_Cut(musvoice_t *v)
{
    int i = v - mus_v;
    SPU_VOICE(MUS_VOICE0 + i, 5) = (v->z->adsr2 & 0xffc0) | 0x20 | 6;
    Mus_Release(v);
}

static const gmzone_t *Mus_Zone(int channel, int note)
{
    int r, r1;
    if (channel == 15) {
        r = mus_bank->drumzone[note];
        return r >= 0 && r < mus_bank->numzones ? &mus_zones[r] : NULL;
    }
    r = mus_bank->progstart[mus_ch[channel].program];
    r1 = mus_bank->progstart[mus_ch[channel].program + 1];
    for (; r < r1; r++) {
        if (note >= mus_regions[r].keylo && note <= mus_regions[r].keyhi) {
            return &mus_zones[mus_regions[r].zone];
        }
    }
    return NULL;
}

static void Mus_NoteOn(int channel, int note, int velocity)
{
    const gmzone_t *z = Mus_Zone(channel, note);
    musvoice_t *v;
    int i;

    if (!z) {
        return;
    }
    if (z->excl) {
        for (i = 0; i < MUS_VOICES; i++) {
            musvoice_t *o = &mus_v[i];
            if (o->active && o->channel == channel && o->z->excl == z->excl) {
                Mus_Cut(o);
            }
        }
    }
    if (velocity < 8) {
        return;                     /* below -48 dB: not worth a voice */
    }
    v = Mus_Alloc();
    i = v - mus_v;
    v->active = 1;
    v->channel = channel;
    v->note = note;
    v->velocity = velocity;
    v->sustained = 0;
    v->z = z;
    v->start = mus_ticks;
    if (z->flags & ZF_SCALED) {
        v->note32 = z->rootkey * 32 + ((note - z->rootkey) * 32 * z->scale) / 100;
    } else {
        v->note32 = note * 32;
    }
    Mus_SetVolume(v);
    Mus_SetPitch(v);
    SPU_VOICE(MUS_VOICE0 + i, 3) = z->addr >> 3;
    SPU_VOICE(MUS_VOICE0 + i, 4) = z->adsr1;
    SPU_VOICE(MUS_VOICE0 + i, 5) = z->adsr2;
    Mus_KeyOn(i);
}

static void Mus_NoteOff(int channel, int note)
{
    int i;
    for (i = 0; i < MUS_VOICES; i++) {
        musvoice_t *v = &mus_v[i];
        if (v->active == 1 && v->channel == channel && v->note == note && !(v->z->flags & ZF_DRUM)) {
            if (mus_ch[channel].hold) {
                v->sustained = 1;
            } else {
                Mus_Release(v);
            }
        }
    }
}

static void Mus_ChannelOff(int channel, int cut)
{
    int i;
    for (i = 0; i < MUS_VOICES; i++) {
        musvoice_t *v = &mus_v[i];
        if (v->active && v->channel == channel) {
            if (cut) {
                Mus_Cut(v);
            } else if (v->active == 1) {
                Mus_Release(v);
            }
        }
    }
}

static void Mus_ChannelUpdate(int channel, int pitch)
{
    int i;
    for (i = 0; i < MUS_VOICES; i++) {
        musvoice_t *v = &mus_v[i];
        if (v->active && v->channel == channel) {
            if (pitch) {
                Mus_SetPitch(v);
            } else {
                Mus_SetVolume(v);
            }
        }
    }
}

static void Mus_PedalUp(int channel)
{
    int i;
    for (i = 0; i < MUS_VOICES; i++) {
        musvoice_t *v = &mus_v[i];
        if (v->active == 1 && v->channel == channel && v->sustained) {
            Mus_Release(v);
        }
    }
}

static void Mus_ResetChannels(void)
{
    int i;
    for (i = 0; i < 16; i++) {
        mus_ch[i].program = 0;
        mus_ch[i].volume = 100;
        mus_ch[i].pan = 64;
        mus_ch[i].expression = 127;
        mus_ch[i].velocity = 127;
        mus_ch[i].bend = 0;
        mus_ch[i].hold = 0;
    }
}

/* silence every music voice; the key offs go out with the next vertical blank (main thread only) */
static void Mus_AllOff(void)
{
    int i;
    EnterCriticalSection();
    for (i = 0; i < MUS_VOICES; i++) {
        mus_v[i].active = 0;
        Mus_KeyOff(i);
    }
    ExitCriticalSection();
}

/* events up to the next delay */
static void Mus_Events(void)
{
    while (mus_state == 1 && !mus_delay) {
        int ev, type, ch, a, b;
        if (mus_pos >= mus_end) {
            type = 6;
            ev = 0;
            ch = 0;
        } else {
            ev = *mus_pos++;
            type = (ev >> 4) & 7;
            ch = ev & 15;
        }
        switch (type) {
        case 0:
            Mus_NoteOff(ch, *mus_pos++ & 0x7f);
            break;
        case 1:
            a = *mus_pos++;
            if (a & 0x80) {
                mus_ch[ch].velocity = *mus_pos++ & 0x7f;
            }
            Mus_NoteOn(ch, a & 0x7f, mus_ch[ch].velocity);
            break;
        case 2:
            mus_ch[ch].bend = (*mus_pos++ >> 1) - 64;
            Mus_ChannelUpdate(ch, 1);
            break;
        case 3:
            a = *mus_pos++;
            if (a == 10) {
                Mus_ChannelOff(ch, 1);
            } else if (a == 11) {
                Mus_ChannelOff(ch, 0);
            } else if (a == 14) {
                mus_ch[ch].bend = 0;
                mus_ch[ch].expression = 127;
                if (mus_ch[ch].hold) {
                    mus_ch[ch].hold = 0;
                    Mus_PedalUp(ch);
                }
                Mus_ChannelUpdate(ch, 1);
                Mus_ChannelUpdate(ch, 0);
            }
            break;
        case 4:
            a = *mus_pos++;
            b = *mus_pos++;
            if (b > 127) {
                b = 127;
            }
            switch (a) {
            case 0:
                mus_ch[ch].program = b;
                break;
            case 3:
                mus_ch[ch].volume = b;
                Mus_ChannelUpdate(ch, 0);
                break;
            case 4:
                mus_ch[ch].pan = b;
                Mus_ChannelUpdate(ch, 0);
                break;
            case 5:
                mus_ch[ch].expression = b;
                Mus_ChannelUpdate(ch, 0);
                break;
            case 8:
                mus_ch[ch].hold = b >= 64;
                if (!mus_ch[ch].hold) {
                    Mus_PedalUp(ch);
                }
                break;
            }
            break;
        case 5:
            break;
        case 6:
            if (mus_looping) {
                int i;
                for (i = 0; i < MUS_VOICES; i++) {
                    if (mus_v[i].active == 1 && !(mus_v[i].z->flags & ZF_DRUM)) {
                        Mus_Release(&mus_v[i]);
                    }
                }
                mus_pos = mus_score;
                ev = 0;
                break;
            }
            for (ch = 0; ch < 16; ch++) {
                Mus_ChannelOff(ch, 0);
            }
            mus_state = 0;
            return;
        default:
            mus_pos++;
            break;
        }
        if (ev & 0x80) {
            int d = 0, c;
            do {
                c = *mus_pos++;
                d = (d << 7) | (c & 0x7f);
            } while (c & 0x80);
            mus_delay = d;
        }
    }
}

/* one 1/140 s step */
static void Mus_Tick(void)
{
    mus_ticks++;
    if (mus_delay > 0) {
        mus_delay--;
    }
    Mus_Events();
}

/* vertical blank interrupt */
static void Mus_VSync(void)
{
    int i;
    if (sfx_kon | sfx_koff) {
        koff[0] |= sfx_koff;
        kon[0] = (kon[0] & ~sfx_koff) | sfx_kon;
        koff[0] &= ~sfx_kon;
        sfx_kon = sfx_koff = 0;
    }
    if (mus_state != 1) {
        Mus_FlushKeys();
        return;
    }
    mus_acc += 140;
    while (mus_acc >= r_vsyncrate && mus_state == 1) {
        mus_acc -= r_vsyncrate;
        Mus_Tick();
    }
    /* voices whose envelope or sample ended are free again */
    for (i = 0; i < MUS_VOICES; i++) {
        musvoice_t *v = &mus_v[i];
        if (v->active && mus_ticks - v->start >= 3 && !SPU_VOICE(MUS_VOICE0 + i, 6)) {
            v->active = 0;
        }
    }
    Mus_FlushKeys();
}

void I_MusicInit(void)
{
    int i;
    for (i = 0; i < 128; i++) {
        sqtab[i] = (unsigned short)(((unsigned long)i * i * 32767) / (127 * 127));
    }
    for (i = 0; i < MUS_VOICES; i++) {
        mus_v[i].active = 0;
        SPU_VOICE(MUS_VOICE0 + i, 0) = 0;
        SPU_VOICE(MUS_VOICE0 + i, 1) = 0;
    }
    Mus_ResetChannels();
    if (!mus_installed) {
        VSyncCallback(Mus_VSync);
        mus_installed = 1;
    }
}

void I_MusicUpdate(void)
{
}

void I_InitMusic(void)
{
}

void I_ShutdownMusic(void)
{
    mus_state = 0;
    Mus_AllOff();
}

void I_SetMusicVolume(int volume)
{
    int i, old = mus_state;
    if (volume < 0) {
        volume = 0;
    }
    if (volume > 15) {
        volume = 15;
    }
    mus_state = 0;
    mus_volume = volume;
    for (i = 0; i < MUS_VOICES; i++) {
        if (mus_v[i].active) {
            Mus_SetVolume(&mus_v[i]);
        }
    }
    mus_state = old;
}

void I_PauseSong(int handle)
{
    if (mus_state == 1) {
        mus_state = 2;
        Mus_AllOff();
    }
}

void I_ResumeSong(int handle)
{
    if (mus_state == 2) {
        mus_state = 1;
    }
}

/* the instrument table of the next song (NULL: the song stays silent) */
void I_SetMusicBank(const void *bank)
{
    const gmbank_t *b = (const gmbank_t *)bank;
    mus_state = 0;
    Mus_AllOff();                   /* the voices point into the old table */
    if (b && b->magic[0] == 'M' && b->magic[1] == 'U' && b->magic[2] == 'S' && b->magic[3] == 'G') {
        mus_bank = b;
        mus_regions = (const gmregion_t *)(b + 1);
        mus_zones = (const gmzone_t *)(mus_regions + b->numregions);
    } else {
        mus_bank = NULL;
    }
}

int I_RegisterSong(void *data)
{
    mus_pending = (const unsigned char *)data;
    return 1;
}

void I_PlaySong(int handle, int looping)
{
    const unsigned char *d = mus_pending;
    int len, start;

    mus_state = 0;
    Mus_AllOff();
    if (!d || !mus_bank || d[0] != 'M' || d[1] != 'U' || d[2] != 'S' || d[3] != 0x1a) {
        return;
    }
    len = d[4] | (d[5] << 8);
    start = d[6] | (d[7] << 8);
    mus_score = d + start;
    mus_end = mus_score + len;
    mus_pos = mus_score;
    mus_delay = 0;
    mus_acc = 0;
    mus_looping = looping;
    Mus_ResetChannels();
    mus_state = 1;
}

void I_StopSong(int handle)
{
    mus_state = 0;
    Mus_AllOff();
}

void I_UnRegisterSong(int handle)
{
    mus_state = 0;
    mus_pending = NULL;
}

#ifdef TEST
/* the music voices' SPU registers (automated tests) */
void I_MusicDebug(void)
{
    int i;
    for (i = 0; i < MUS_VOICES; i++) {
        musvoice_t *v = &mus_v[i];
        int r = MUS_VOICE0 + i;
        if (!v->active) {
            continue;
        }
        printf("  v%02d a%d ch%2d n%3d vel%3d addr %05lx pitch %04x adsr %04x %04x envx %04x vol %04x %04x\n", i,
               v->active, v->channel, v->note, v->velocity, v->z->addr, SPU_VOICE(r, 2), SPU_VOICE(r, 4),
               SPU_VOICE(r, 5), SPU_VOICE(r, 6), SPU_VOICE(r, 0), SPU_VOICE(r, 1));
    }
}
#endif

/* number of voices sounding (automated tests) */
int I_MusicVoices(void)
{
    int i, n = 0;
    for (i = 0; i < MUS_VOICES; i++) {
        n += mus_v[i].active != 0;
    }
    return n;
}
