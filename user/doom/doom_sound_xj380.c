#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <xapi.h>

#include "deh_str.h"
#include "doomtype.h"
#include "i_sound.h"
#include "i_timer.h"
#include "m_misc.h"
#include "w_wad.h"
#include "z_zone.h"

#define XJ_SOUND_CHANNELS 16
#define XJ_SOUND_RATE     44100
#define XJ_MIX_FRAMES     (XJ_SOUND_RATE / TICRATE)

typedef struct
{
    int16_t *samples;
    uint32_t frames;
    uint32_t rate;
} xj_sound_sample_t;

typedef struct
{
    sfxinfo_t         *sfx;
    xj_sound_sample_t *sample;
    uint32_t           pos_fp;
    uint32_t           step_fp;
    int                left;
    int                right;
    boolean            active;
} xj_sound_channel_t;

static xj_sound_channel_t channels[XJ_SOUND_CHANNELS];
static boolean            sound_initialized;
static boolean            use_sfx_prefix;

int   use_libsamplerate   = 0;
float libsamplerate_scale = 0.65f;

static int16_t clamp_s16(int32_t value)
{
    if (value > 32767) return 32767;
    if (value < -32768) return -32768;
    return (int16_t)value;
}

static uint16_t read_u16le(const byte *data)
{
    return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t read_u32le(const byte *data)
{
    return (uint32_t)(data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24));
}

static void get_sfx_lump_name(sfxinfo_t *sfx, char *buf, size_t buf_len)
{
    if (sfx->link != NULL) sfx = sfx->link;

    if (use_sfx_prefix) { M_snprintf(buf, buf_len, "ds%s", DEH_String(sfx->name)); }
    else { M_StringCopy(buf, DEH_String(sfx->name), buf_len); }
}

static boolean cache_sfx(sfxinfo_t *sfx)
{
    byte        *data;
    unsigned int lumplen;
    uint32_t     sample_rate;
    uint32_t     length;

    data    = W_CacheLumpNum(sfx->lumpnum, PU_STATIC);
    lumplen = W_LumpLength(sfx->lumpnum);

    if (lumplen < 8 || data[0] != 0x03 || data[1] != 0x00)
    {
        W_ReleaseLumpNum(sfx->lumpnum);
        return false;
    }

    sample_rate = read_u16le(data + 2);
    length      = read_u32le(data + 4);
    if (length > lumplen - 8 || length <= 48 || sample_rate == 0)
    {
        W_ReleaseLumpNum(sfx->lumpnum);
        return false;
    }

    data += 16;
    length -= 32;

    xj_sound_sample_t *sample = (xj_sound_sample_t *)malloc(sizeof(xj_sound_sample_t));
    if (sample == NULL)
    {
        W_ReleaseLumpNum(sfx->lumpnum);
        return false;
    }

    sample->samples = (int16_t *)malloc((size_t)length * sizeof(int16_t));
    if (sample->samples == NULL)
    {
        free(sample);
        W_ReleaseLumpNum(sfx->lumpnum);
        return false;
    }

    sample->frames = length;
    sample->rate   = sample_rate;
    for (uint32_t i = 0; i < length; ++i)
    {
        sample->samples[i] = (int16_t)(((int)data[i + 8] - 128) << 8);
    }

    sfx->driver_data = sample;
    W_ReleaseLumpNum(sfx->lumpnum);
    return true;
}

static boolean lock_sound(sfxinfo_t *sfx)
{
    if (sfx->driver_data != NULL) return true;
    return cache_sfx(sfx);
}

static int get_sfx_lump_num(sfxinfo_t *sfx)
{
    char namebuf[9];

    get_sfx_lump_name(sfx, namebuf, sizeof(namebuf));
    return W_GetNumForName(namebuf);
}

static void update_sound_params(int handle, int vol, int sep)
{
    if (!sound_initialized || handle < 0 || handle >= XJ_SOUND_CHANNELS) return;
    if (!channels[handle].active) return;

    int left  = ((254 - sep) * vol) / 127;
    int right = (sep * vol) / 127;
    if (left < 0) left = 0;
    if (left > 255) left = 255;
    if (right < 0) right = 0;
    if (right > 255) right = 255;

    channels[handle].left  = left;
    channels[handle].right = right;
}

static int start_sound(sfxinfo_t *sfx, int channel, int vol, int sep)
{
    if (!sound_initialized || channel < 0 || channel >= XJ_SOUND_CHANNELS) return -1;
    if (!lock_sound(sfx)) return -1;

    channels[channel].sfx     = sfx;
    channels[channel].sample  = (xj_sound_sample_t *)sfx->driver_data;
    channels[channel].pos_fp  = 0;
    channels[channel].step_fp = (channels[channel].sample->rate << 16) / XJ_SOUND_RATE;
    if (channels[channel].step_fp == 0) channels[channel].step_fp = 1 << 16;
    channels[channel].active = true;
    update_sound_params(channel, vol, sep);
    return channel;
}

static void stop_sound(int handle)
{
    if (handle < 0 || handle >= XJ_SOUND_CHANNELS) return;
    channels[handle].active = false;
    channels[handle].sfx    = NULL;
    channels[handle].sample = NULL;
}

static boolean sound_is_playing(int handle)
{
    return sound_initialized && handle >= 0 && handle < XJ_SOUND_CHANNELS && channels[handle].active;
}

static void mix_and_submit(void)
{
    int16_t pcm[XJ_MIX_FRAMES * 2];

    for (int frame = 0; frame < XJ_MIX_FRAMES; ++frame)
    {
        int32_t left  = 0;
        int32_t right = 0;

        for (int ch = 0; ch < XJ_SOUND_CHANNELS; ++ch)
        {
            xj_sound_channel_t *voice = &channels[ch];
            if (!voice->active || voice->sample == NULL) continue;

            uint32_t sample_index = voice->pos_fp >> 16;
            if (sample_index >= voice->sample->frames)
            {
                stop_sound(ch);
                continue;
            }

            int32_t sample = voice->sample->samples[sample_index];
            left += (sample * voice->left) / 255;
            right += (sample * voice->right) / 255;
            voice->pos_fp += voice->step_fp;
        }

        pcm[frame * 2]     = clamp_s16(left);
        pcm[frame * 2 + 1] = clamp_s16(right);
    }

    xapi_AudioWrite(pcm, XJ_MIX_FRAMES);
}

static void update_sound(void)
{
    if (sound_initialized) mix_and_submit();
}

static void precache_sounds(sfxinfo_t *sounds, int num_sounds)
{
    (void)sounds;
    (void)num_sounds;
}

static boolean init_sound(boolean _use_sfx_prefix)
{
    use_sfx_prefix = _use_sfx_prefix;
    memset(channels, 0, sizeof(channels));
    if (xapi_AudioOpen(XJ_SOUND_RATE, 2, XAPI_AUDIO_FMT_S16_LE) != 0)
    {
        fprintf(stderr, "XJ380 audio: HDA PCM output unavailable; continuing without SFX.\n");
        return false;
    }

    sound_initialized = true;
    return true;
}

static void shutdown_sound(void)
{
    if (!sound_initialized) return;
    memset(channels, 0, sizeof(channels));
    xapi_AudioClose();
    sound_initialized = false;
}

static snddevice_t sound_devices[] = {
    SNDDEVICE_SB,
};

sound_module_t DG_sound_module = {
    sound_devices,
    arrlen(sound_devices),
    init_sound,
    shutdown_sound,
    get_sfx_lump_num,
    update_sound,
    update_sound_params,
    start_sound,
    stop_sound,
    sound_is_playing,
    precache_sounds,
};

static boolean music_init(void) { return true; }
static void music_shutdown(void) {}
static void music_set_volume(int volume) { (void)volume; }
static void music_pause(void) {}
static void music_resume(void) {}
static void *music_register(void *data, int len)
{
    (void)data;
    (void)len;
    return NULL;
}
static void music_unregister(void *handle) { (void)handle; }
static void music_play(void *handle, boolean looping)
{
    (void)handle;
    (void)looping;
}
static void music_stop(void) {}
static boolean music_is_playing(void) { return false; }
static void music_poll(void) {}

static snddevice_t music_devices[] = {
    SNDDEVICE_GENMIDI,
};

music_module_t DG_music_module = {
    music_devices,
    arrlen(music_devices),
    music_init,
    music_shutdown,
    music_set_volume,
    music_pause,
    music_resume,
    music_register,
    music_unregister,
    music_play,
    music_stop,
    music_is_playing,
    music_poll,
};
