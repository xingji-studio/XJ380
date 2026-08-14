#include "./include/libsys.h"

extern "C" int xapi_AudioOpen(uint32_t rate, uint16_t channels, uint16_t format)
{
    return (int)enter_syscall(XAPI_AUDIO_OPEN, rate, channels, format, 0, 0, 0);
}

extern "C" int64_t xapi_AudioWrite(const void *samples, uint64_t frames)
{
    return (int64_t)enter_syscall(XAPI_AUDIO_WRITE, (uint64_t)samples, frames, 0, 0, 0, 0);
}

extern "C" int xapi_AudioClose(void)
{
    return (int)enter_syscall(XAPI_AUDIO_CLOSE, 0, 0, 0, 0, 0, 0);
}
