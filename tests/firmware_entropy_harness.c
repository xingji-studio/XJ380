// SPDX-License-Identifier: Apache-2.0
#include <assert.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t UINT8;
typedef uint32_t UINT32;
typedef uint64_t UINTN, EFI_STATUS;
typedef struct { UINT32 a; uint16_t b, c; UINT8 d[8]; } EFI_GUID;
#define EFIAPI __attribute__((ms_abi))
#define EFI_SUCCESS 0
struct EFI_BOOT_SERVICES
{
    EFI_STATUS (*LocateProtocol)(EFI_GUID *, void *, void **);
};
#include "../OpenXJ380/boot/include/firmware_entropy.h"

enum Scenario { ABSENT, GOOD_RNG, BAD_RNG, SHORT_TPM, BAD_SIZE, BAD_CODE, ZERO_COUNT, BAD_TAG, PARTIAL };
static enum Scenario scenario;
static unsigned calls;

static EFIAPI EFI_STATUS rng(void *protocol, EFI_GUID *algorithm, UINTN len, UINT8 *out)
{
    assert(protocol && !algorithm && len == XJ_SEED_BYTES);
    memset(out, 31, len);
    if (scenario == GOOD_RNG) out[1] = 5;
    return EFI_SUCCESS;
}

static EFIAPI EFI_STATUS submit(void *protocol, UINT32 size, UINT8 *cmd, UINT32 limit, UINT8 *reply)
{
    assert(protocol && size == 12 && limit == 12 + XJ_SEED_BYTES);
    assert(!memcmp(cmd, "\x80\x01\x00\x00\x00\x0c\x00\x00\x01\x7b\x00", 11));
    assert(cmd[11] == XJ_SEED_BYTES - 16 * calls);
    ++calls;
    UINT8 count = cmd[11] < 16 ? cmd[11] : 16;
    reply[0] = 0x80;
    reply[1] = scenario == BAD_TAG ? 2 : 1;
    reply[5] = 12 + count + (scenario == BAD_SIZE);
    reply[9] = scenario == BAD_CODE;
    reply[11] = scenario == ZERO_COUNT ? 0 : count;
    memset(reply + 12, calls, count);
    return scenario == PARTIAL && calls == 2 ? 1 : EFI_SUCCESS;
}

static EFI_STATUS locate(EFI_GUID *guid, void *registration, void **protocol)
{
    static XJ_EFI_RNG random = {0, rng};
    static XJ_EFI_TCG2 tpm = {0, 0, 0, submit};
    assert(!registration);
    if (scenario == ABSENT) return 1;
    if (guid->a == 0x3152bca5)
    {
        *protocol = &random;
        return EFI_SUCCESS;
    }
    assert(guid->a == 0x607f766c && scenario != GOOD_RNG);
    if (scenario == BAD_RNG) return 1;
    *protocol = &tpm;
    return EFI_SUCCESS;
}

int main(void)
{
    struct EFI_BOOT_SERVICES bs = {locate};
    for (scenario = ABSENT; scenario <= PARTIAL; ++scenario)
    {
        calls = 0;
        XJ_BOOT_ENTROPY seed, empty = {0};
        memset(&seed, 0xcc, sizeof(seed));
        int ok = boot_firmware_seed(&bs, &seed);
        if (scenario == GOOD_RNG || scenario == SHORT_TPM)
        {
            assert(ok && xj_seed_valid(&seed));
            if (scenario == GOOD_RNG) assert(seed.source == XJ_SEED_EFI && calls == 0);
            else
            {
                assert(seed.source == XJ_SEED_TPM && calls == 3);
                for (unsigned i = 0; i < XJ_SEED_BYTES; ++i) assert(seed.bytes[i] == 1 + i / 16);
            }
            seed.length--;
            assert(!xj_seed_valid(&seed));
        }
        else assert(!ok && !memcmp(&seed, &empty, sizeof(seed)));
    }
}
