#include <proto.hpp>
#include <errno.h>

extern "C" int __real__Z18hda_audio_progressPy(uint64_t *completed);

extern "C" int __wrap__Z18hda_audio_progressPy(uint64_t *completed)
{
    static bool injected;
    int result = __real__Z18hda_audio_progressPy(completed);
    if (!result && !injected && *completed >= 2)
    {
        injected = true;
        write_serial_string("AUDIO_RUNTIME injected DMA loss\n");
        return -EIO;
    }
    return result;
}
