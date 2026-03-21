#pragma once

enum {
    AUDIO_BACKEND_NONE  = 0,
    AUDIO_BACKEND_HDA   = 1,
    AUDIO_BACKEND_SB16  = 2,
    AUDIO_BACKEND_PCSPK = 3,
};

void audio_init();
int  audio_play_test_sound();
