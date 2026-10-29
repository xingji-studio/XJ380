#include <xaudio.h>
#include <xaudio_player.h>
#include <xtuiapi.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>

static bool check(bool condition, const char *name)
{
    char text[160];
    snprintf(text, sizeof(text), "XAudio: %s %s\n", condition ? "PASS" : "FAIL", name);
    xapi_OutputSerial(text);
    return condition;
}

static XAudioDesc description(unsigned rate, unsigned channels)
{
    XAudioDesc d = {};
    d.size = sizeof(d);
    d.version = XAUDIO_ABI_VERSION;
    d.direction = XAUDIO_PLAYBACK;
    d.format = XAUDIO_S16_LE;
    d.sample_rate = rate;
    d.channels = channels;
    return d;
}

static bool write_all(XAudioHandle stream, const int16_t *pcm, unsigned channels, unsigned frames)
{
    unsigned done = 0;
    while (done < frames)
    {
        XAudioResult n = xapi_AudioWrite(stream, pcm + done * channels, frames - done, 2000);
        if (n <= 0) return false;
        done += (unsigned)n;
    }
    return true;
}

static bool player_test(const char *path)
{
    XAudioPlayer p;
    if (!check(xapi_AudioPlayerOpen(path, &p) == 0, path)) return false;
    bool ok = check(xapi_AudioPlayerSetVolume(p, 32768) == 0, "player volume");
    ok &= check(xapi_AudioPlayerPlay(p) == 0, "player start");
    XAudioPlayerStatus status = {};
    status.size = sizeof(status);
    status.version = XAUDIO_ABI_VERSION;
    bool done = false;
    for (unsigned i = 0; i < 1000; ++i)
    {
        if (xapi_AudioPlayerQuery(p, &status) < 0 || status.state == XAUDIO_PLAYER_ERROR) break;
        if (status.state == XAUDIO_PLAYER_COMPLETED) { done = true; break; }
        xapi_Sleep(10);
    }
    ok &= check(done && status.position_ns > 0, "player hardware completion");
    ok &= check(xapi_AudioPlayerSeek(p, 0) == 0, "player seek");
    ok &= check(xapi_AudioPlayerClose(p) == 0, "player join/close");
    return ok;
}

extern "C" int main(int argc, char **argv)
{
    xapi_OutputSerial((char *)"XAudio: smoke begin\n");
    XAudioHandle a = 0, b = 0;
    XAudioDesc da = description(48000, 2), db = description(44100, 1);
    if (!check(xapi_AudioOpen(&da, &a) == 0, "open stereo") ||
        !check(xapi_AudioOpen(&db, &b) == 0, "open concurrent mono")) return 1;
    int16_t stereo[512], mono[256];
    bool ok = true;
    for (unsigned block = 0; block < 32; ++block)
    {
        for (unsigned i = 0; i < 256; ++i)
        {
            stereo[i * 2] = stereo[i * 2 + 1] = ((block * 256 + i) / 55 & 1) ? 4000 : -4000;
            mono[i] = ((block * 256 + i) / 33 & 1) ? 3000 : -3000;
        }
        if (!write_all(a, stereo, 2, 256) || !write_all(b, mono, 1, 256)) { ok = false; break; }
        if (!block)
        {
            ok &= xapi_AudioControl(a, XAUDIO_START) == 0;
            ok &= xapi_AudioControl(b, XAUDIO_START) == 0;
        }
    }
    ok &= check(ok, "concurrent writes and resampling");
    uint32_t events = 0;
    ok &= check(xapi_AudioControl(a, XAUDIO_DRAIN) == 0 &&
                xapi_AudioWait(a, XAUDIO_DRAINED, 3000, &events) == 0 && (events & XAUDIO_DRAINED), "stereo drain");
    ok &= check(xapi_AudioControl(b, XAUDIO_DRAIN) == 0 &&
                xapi_AudioWait(b, XAUDIO_DRAINED, 3000, &events) == 0 && (events & XAUDIO_DRAINED), "mono drain");
    XAudioStatus status = {};
    status.size = sizeof(status); status.version = 1;
    ok &= check(xapi_AudioQuery(a, &status) == 0 && status.played_frames == 8192 && !status.pending_frames,
                "hardware frame accounting");
    ok &= check(xapi_AudioClose(a) == 0 && xapi_AudioClose(b) == 0, "close streams");
    if (argc > 1) ok &= player_test(argv[1]);
    else
    {
        if (access("/xaudio-test.wav", R_OK) == 0) ok &= player_test("/xaudio-test.wav");
        if (access("/xaudio-test.mp3", R_OK) == 0) ok &= player_test("/xaudio-test.mp3");
    }
    xapi_OutputSerial((char *)(ok ? "XAudio: ALL PASS\n" : "XAudio: FAILED\n"));
    return ok ? 0 : 1;
}
