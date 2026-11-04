#include <xaudio_player.h>
#include <xtuiapi.h>
#include <stdio.h>

extern "C" int audio_demo_main(int, char **);

#ifndef AUDIO_RUNTIME_MP3_SECONDS
#define AUDIO_RUNTIME_MP3_SECONDS 1
#endif

static bool mp3_prefix()
{
    XAudioPlayer player = 0;
    XAudioResult result = xapi_AudioPlayerOpen("/xaudio-test.mp3", &player);
    if (result < 0) return false;
    bool ok = xapi_AudioPlayerPlay(player) == 0;
    XAudioPlayerStatus status = {};
    status.size = sizeof(status);
    status.version = XAUDIO_ABI_VERSION;
    bool progressed = false;
    XAudioU64 previous = 0;
    for (unsigned idle = 0; ok && idle < 2000; ++idle)
    {
        ok = xapi_AudioPlayerQuery(player, &status) == 0 && status.state != XAUDIO_PLAYER_ERROR;
        if (ok && status.position_ns >= AUDIO_RUNTIME_MP3_SECONDS * 1000000000ULL)
        {
            progressed = true;
            break;
        }
        if (status.position_ns > previous)
        {
            previous = status.position_ns;
            idle = 0;
        }
        if (status.state == XAUDIO_PLAYER_COMPLETED) break;
        xapi_Sleep(10);
    }
    ok &= progressed;
    char text[200];
    snprintf(text, sizeof(text), "AUDIO_RUNTIME mp3 state=%u error=%lld position_ms=%llu\n",
             status.state, status.error, status.position_ns / 1000000ULL);
    xapi_OutputSerial(text);
    if (ok)
    {
        result = xapi_AudioPlayerStop(player);
        snprintf(text, sizeof(text), "AUDIO_RUNTIME mp3 stop=%lld\n", result);
        xapi_OutputSerial(text);
        ok = result == 0;
        if (ok) ok = xapi_AudioPlayerSeek(player, 0) == 0;
    }
    ok &= xapi_AudioPlayerClose(player) == 0;
    return ok;
}

extern "C" int main()
{
    xapi_OutputSerial((char *)"AUDIO_RUNTIME idle wait begin\n");
    xapi_Sleep(35000);
    char name[] = "audio-demo";
    char path[] = "/audio-probe.wav";
    char *args[] = {name, path, NULL};
    // The test kernel injects one DMA loss. Existing handles must fail; the
    // next ordinary demo invocation must be able to create a fresh session.
#ifndef AUDIO_RUNTIME_NO_FAULT
    bool failed = audio_demo_main(2, args) != 0;
    xapi_OutputSerial((char *)(failed ? "AUDIO_RUNTIME expected DMA failure observed\n" :
                                       "AUDIO_RUNTIME FAIL missing injected failure\n"));
    xapi_Sleep(1000);
#else
    bool failed = true;
#endif
    bool retry = audio_demo_main(2, args) == 0;
    bool mp3 = retry && mp3_prefix();
    bool ok = failed && retry && mp3;
    xapi_OutputSerial((char *)(mp3 ? "AUDIO_RUNTIME bundled MP3 prefix PASS\n" :
                                    "AUDIO_RUNTIME bundled MP3 prefix FAIL\n"));
    xapi_OutputSerial((char *)(ok ? "AUDIO_RUNTIME COMPLETE failures=0\n" : "AUDIO_RUNTIME COMPLETE failures=1\n"));
    return ok ? 0 : 1;
}
