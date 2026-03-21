#include <audio/sound.h>
#include <hda/hda.h>
#include <hda/pcspk.h>
#include <proto.hpp>
#include <sb16.h>

static bool audio_initialized = false;

static void fill_test_wave(int16_t *buffer, size_t samples, uint32_t sample_rate, uint32_t frequency)
{
    if (buffer == NULL || samples == 0 || sample_rate == 0 || frequency == 0) return;

    uint32_t half_period = sample_rate / (frequency * 2);
    if (half_period == 0) half_period = 1;

    size_t ramp = sample_rate / 100;
    if (ramp == 0) ramp = 1;
    if (ramp * 2 > samples) ramp = samples / 2;

    for (size_t i = 0; i < samples; ++i) {
        int32_t sample = ((i / half_period) & 1) ? 14000 : -14000;
        if (ramp > 0) {
            if (i < ramp) {
                sample = sample * (int32_t)i / (int32_t)ramp;
            } else if (i >= samples - ramp) {
                sample = sample * (int32_t)(samples - i) / (int32_t)ramp;
            }
        }
        buffer[i] = (int16_t)sample;
    }
}

void audio_init()
{
    if (audio_initialized) return;
    audio_initialized = true;

    hda_init();
    sb16_init();
}

static int play_hda_test_sound()
{
    const uint32_t rate        = 48000;
    const uint32_t duration_ms = 320;
    const uint32_t frequency   = 440;
    const size_t   samples     = (size_t)rate * duration_ms / 1000;
    const size_t   bytes       = samples * sizeof(int16_t);
    const size_t   pages       = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t       phys        = alloc_frames(pages);

    if (phys == 0) return AUDIO_BACKEND_NONE;

    int16_t *buffer = (int16_t *)phys_to_virt(phys);
    memset(buffer, 0, pages * PAGE_SIZE);
    fill_test_wave(buffer, samples, rate, frequency);

    hda_play_pcm((void *)(uintptr_t)phys, (uint32_t)bytes, rate, 1, 16);
    delay_ms_hp(duration_ms + 80);
    hda_stop();
    free_frames(phys, pages);
    return AUDIO_BACKEND_HDA;
}

static int play_sb16_test_sound()
{
    const uint32_t rate        = 22050;
    const uint32_t duration_ms = 300;
    const uint32_t frequency   = 440;
    const size_t   samples     = (size_t)rate * duration_ms / 1000;
    const size_t   bytes       = samples * sizeof(int16_t);
    int16_t       *buffer      = (int16_t *)malloc(bytes);

    if (buffer == NULL) return AUDIO_BACKEND_NONE;

    fill_test_wave(buffer, samples, rate, frequency);
    sb16_set_sample_rate((uint16_t)rate);
    sb16_set_volume(15, 15);
    sb16_send_data((const uint8_t *)buffer, bytes);
    delay_ms_hp(duration_ms + 80);
    free(buffer);
    return AUDIO_BACKEND_SB16;
}

static int play_pcspk_test_sound()
{
    static const uint32_t notes[] = {523, 659, 784};

    pcspk_init();
    for (size_t i = 0; i < sizeof(notes) / sizeof(notes[0]); ++i) {
        pcspk_play(notes[i]);
        delay_ms_hp(120);
        pcspk_stop();
        delay_ms_hp(30);
    }
    return AUDIO_BACKEND_PCSPK;
}

int audio_play_test_sound()
{
    audio_init();

    if (hda_is_available()) return play_hda_test_sound();
    if (sb16_is_available()) return play_sb16_test_sound();
    return play_pcspk_test_sound();
}
