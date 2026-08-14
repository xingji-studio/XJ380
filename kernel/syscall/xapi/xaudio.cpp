#include <cpu/lock.h>
#include <errno.h>
#include <hda/hda.h>
#include <hda/vsound.h>
#include <mm/uaccess.h>
#include <syscall/pxapi.h>
#include <syscall/xapi_user.h>
#include <task/pcb.h>
#include <task/scheduler.h>

static spin_t   g_xapi_audio_lock   = SPIN_INIT;
static vsound_t g_xapi_audio_device = NULL;
static pcb_t    g_xapi_audio_owner  = NULL;

static pcb_t xapi_audio_current_process()
{
    tcb_t task = get_current_task();
    return task != NULL ? task->parent_group : NULL;
}

uint64_t do_xapi_AudioOpen(uint64_t rate, uint64_t channels, uint64_t fmt)
{
    if (rate != 44100 || channels != 2 || fmt != XAPI_AUDIO_FMT_S16_LE) return (uint64_t)-EINVAL;

    pcb_t process = xapi_audio_current_process();
    if (process == NULL) return (uint64_t)-EFAULT;

    spin_lock(&g_xapi_audio_lock);
    if (g_xapi_audio_owner != NULL)
    {
        spin_unlock(&g_xapi_audio_lock);
        return (uint64_t)-EBUSY;
    }

    vsound_t snd = vsound_find("hda");
    if (snd == NULL)
    {
        spin_unlock(&g_xapi_audio_lock);
        return (uint64_t)-ENODEV;
    }

    snd->fmt      = SOUND_FMT_S16;
    snd->channels = 2;
    snd->rate     = 44100;
    snd->volume   = 1.0f;
    if (vsound_open(snd) != 0)
    {
        spin_unlock(&g_xapi_audio_lock);
        return (uint64_t)-EBUSY;
    }

    g_xapi_audio_device = snd;
    g_xapi_audio_owner  = process;
    spin_unlock(&g_xapi_audio_lock);

    size_t silence_frames = snd->bufsize / snd->bytes_per_sample;
    int16_t *silence = (int16_t *)calloc(silence_frames * snd->channels, sizeof(int16_t));
    if (silence == NULL ||
        vsound_write(snd, (uint64_t *)silence, silence_frames) != (ssize_t)silence_frames ||
        vsound_write(snd, (uint64_t *)silence, silence_frames) != (ssize_t)silence_frames)
    {
        free(silence);
        xapi_audio_release_process(process);
        return (uint64_t)-EIO;
    }
    free(silence);
    return 0;
}

uint64_t do_xapi_AudioWrite(uint64_t samples, uint64_t frames)
{
    if (samples == 0) return (uint64_t)-EFAULT;
    if (frames == 0) return 0;

    pcb_t process = xapi_audio_current_process();
    if (process == NULL) return (uint64_t)-EFAULT;

    spin_lock(&g_xapi_audio_lock);
    vsound_t snd = (process == g_xapi_audio_owner) ? g_xapi_audio_device : NULL;
    spin_unlock(&g_xapi_audio_lock);
    if (snd == NULL) return (uint64_t)-ENODEV;

    page_directory_t *pagedir = xapi_current_pagedir();
    if (pagedir == NULL) return (uint64_t)-EFAULT;

    const size_t frame_bytes      = sizeof(int16_t) * 2;
    const size_t max_chunk_frames = XAPI_IO_BOUNCE_BYTES / frame_bytes;
    if (frames > (uint64_t)-1 / frame_bytes) return (uint64_t)-EOVERFLOW;

    int16_t     *bounce           = (int16_t *)malloc(max_chunk_frames * frame_bytes);
    if (bounce == NULL) return (uint64_t)-ENOMEM;

    uint64_t total = 0;
    while (total < frames)
    {
        size_t chunk_frames = (size_t)MIN(frames - total, (uint64_t)max_chunk_frames);
        size_t chunk_bytes  = chunk_frames * frame_bytes;
        uint64_t byte_offset = total * frame_bytes;
        if (samples > (uint64_t)-1 - byte_offset ||
            !copy_from_user_pagedir(pagedir, bounce, (const void *)(samples + byte_offset), chunk_bytes))
        {
            free(bounce);
            return total > 0 ? total : (uint64_t)-EFAULT;
        }

        ssize_t written = vsound_write(snd, (uint64_t *)bounce, chunk_frames);
        if (written < 0)
        {
            free(bounce);
            return total > 0 ? total : (uint64_t)-EIO;
        }
        total += (uint64_t)written;
        if ((size_t)written < chunk_frames) break;
    }

    free(bounce);
    return total;
}

uint64_t do_xapi_AudioClose()
{
    pcb_t process = xapi_audio_current_process();
    if (process == NULL) return (uint64_t)-EFAULT;

    spin_lock(&g_xapi_audio_lock);
    if (process != g_xapi_audio_owner)
    {
        spin_unlock(&g_xapi_audio_lock);
        return (uint64_t)-ENODEV;
    }

    vsound_t snd = g_xapi_audio_device;
    g_xapi_audio_device = NULL;
    g_xapi_audio_owner  = NULL;
    spin_unlock(&g_xapi_audio_lock);

    if (snd != NULL) vsound_close(snd);
    return 0;
}

void xapi_audio_release_process(pcb_t process)
{
    if (process == NULL) return;

    spin_lock(&g_xapi_audio_lock);
    if (process != g_xapi_audio_owner)
    {
        spin_unlock(&g_xapi_audio_lock);
        return;
    }

    vsound_t snd = g_xapi_audio_device;
    g_xapi_audio_device = NULL;
    g_xapi_audio_owner  = NULL;
    spin_unlock(&g_xapi_audio_lock);

    if (snd != NULL) vsound_close(snd);
}
