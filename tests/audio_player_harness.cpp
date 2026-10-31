#include "../user/xapi/include/xaudio_player.h"
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <sys/wait.h>

static std::mutex lock;
static XAudioDesc description;
static uint64_t stream_id, accepted, peak, total;
static uint32_t state, volume;
static bool drained;
static bool permission_denied;
extern "C" long long xapi_RequestFileAccess(const char *, unsigned long long) { return permission_denied ? 8 : 0; }
extern "C" unsigned long long enter_syscall(unsigned long long number, unsigned long long a,
    unsigned long long b, unsigned long long c, unsigned long long d, unsigned long long e, unsigned long long f)
{
    long result = syscall(number, a, b, c, d, e, f);
    return result < 0 ? (unsigned long long)-errno : (unsigned long long)result;
}
extern "C" long long xapi_audio_spawn(void *, void (*entry)(void *), void *p, int *tid)
{
    __atomic_store_n(tid, 123, __ATOMIC_RELEASE);
    std::thread([=] { entry(p); __atomic_store_n(tid, 0, __ATOMIC_RELEASE); }).detach();
    return 123;
}
extern "C" XAudioResult xapi_AudioOpen(const XAudioDesc *d, XAudioHandle *id)
{
    std::lock_guard<std::mutex> guard(lock);
    assert(d->channels && d->channels <= 2 && d->format == XAUDIO_S16_LE);
    description = *d; *id = ++stream_id; accepted = peak = 0; drained = false;
    return 0;
}
extern "C" XAudioResult xapi_AudioWrite(XAudioHandle id, const void *data, XAudioU32 frames, XAudioI32)
{
    std::lock_guard<std::mutex> guard(lock);
    assert(id == stream_id);
    unsigned n = frames > 37 ? 37 : frames; // Force decoding to retain every partially written frame.
    for (unsigned i = 0; i < n * description.channels; ++i)
    {
        int sample = ((const int16_t *)data)[i];
        unsigned amplitude = sample < 0 ? -sample : sample;
        if (amplitude > peak) peak = amplitude;
    }
    accepted += n; total += n;
    return n;
}
extern "C" XAudioResult xapi_AudioControl(XAudioHandle, XAudioU32 command)
{
    std::lock_guard<std::mutex> guard(lock);
    state = command == XAUDIO_PAUSE ? XAUDIO_PAUSED : XAUDIO_RUNNING;
    drained = command == XAUDIO_DRAIN;
    return 0;
}
extern "C" XAudioResult xapi_AudioWait(XAudioHandle, XAudioU32, XAudioI32, XAudioU32 *events)
{
    *events = XAUDIO_DRAINED; return 0;
}
extern "C" XAudioResult xapi_AudioQuery(XAudioHandle, XAudioStatus *out)
{
    std::lock_guard<std::mutex> guard(lock);
    out->state = state; out->played_frames = accepted;
    out->events = drained ? XAUDIO_DRAINED : 0;
    return 0;
}
extern "C" XAudioResult xapi_AudioSetVolume(XAudioHandle, XAudioU32 value)
{
    if (value > XAUDIO_VOLUME_ONE) return -EINVAL;
    volume = value; return 0;
}
extern "C" XAudioResult xapi_AudioClose(XAudioHandle) { return 0; }

int main(int argc, char **argv)
{
    assert(argc == 3);
    XAudioPlayer player;
    permission_denied = true;
    assert(xapi_AudioPlayerOpen(argv[1], &player) == -EACCES);
    permission_denied = false;
    assert(xapi_AudioPlayerOpen(argv[2], &player) < 0); // Malformed WAV is rejected before opening a stream.
    assert(xapi_AudioPlayerOpen(argv[1], &player) == 0);
    XAudioPlayerStatus status{}; status.size = sizeof(status); status.version = 1;
    assert(xapi_AudioPlayerQuery(player, &status) == 0 && status.duration_ns == 250000000);
    assert(xapi_AudioPlayerSetVolume(player, 32768) == 0 && volume == 32768);
    assert(xapi_AudioPlayerPlay(player) == 0);
    bool done = false;
    for (unsigned i = 0; i < 3000; ++i)
    {
        assert(xapi_AudioPlayerQuery(player, &status) == 0);
        if (status.state == XAUDIO_PLAYER_COMPLETED) { done = true; break; }
        assert(status.state != XAUDIO_PLAYER_ERROR);
        usleep(1000);
    }
    assert(done && accepted == 11025 && peak > 5000 && status.position_ns == 250000000);
    assert(xapi_AudioPlayerSeek(player, 500000000) == -EINVAL);
    assert(xapi_AudioPlayerSeek(player, 100000000) == 0);
    assert(xapi_AudioPlayerQuery(player, &status) == 0 && status.position_ns == 100000000);
    assert(xapi_AudioPlayerPlay(player) == 0);
    assert(xapi_AudioPlayerPause(player) == 0);
    assert(xapi_AudioPlayerStop(player) == 0);
    assert(xapi_AudioPlayerQuery(player, &status) == 0 && status.state == XAUDIO_PLAYER_READY && status.position_ns == 0);
    pid_t child = fork();
    assert(child >= 0);
    if (!child)
    {
        XAudioPlayer inherited;
        bool valid = xapi_AudioPlayerQuery(player, &status) == -EBADF &&
                     xapi_AudioPlayerOpen(argv[1], &inherited) == -EOPNOTSUPP;
        _exit(valid ? 0 : 1);
    }
    int child_status;
    assert(waitpid(child, &child_status, 0) == child && WIFEXITED(child_status) && WEXITSTATUS(child_status) == 0);
    assert(xapi_AudioPlayerClose(player) == 0);
    assert(xapi_AudioPlayerQuery(player, &status) == -EBADF);
    std::puts("XAudio player: PASS");
}
