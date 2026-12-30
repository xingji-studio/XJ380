// SPDX-License-Identifier: Apache-2.0
// Only the opt-in BIOS queue handoff may need to set PCI Bus Master Enable.
#include <cassert>
#include <cstdint>

constexpr unsigned PCI_DEVICE_MAX = 3, PCI_CONF_COMMAND = 4, PCI_COMMAND_MEMORY = 2, PCI_COMMAND_MASTER = 4;
struct Operation
{
    uint32_t (*read)(unsigned, unsigned, unsigned, unsigned, unsigned);
    void (*write)(unsigned, unsigned, unsigned, unsigned, unsigned, uint32_t);
};
struct pci_device_t
{
    uint32_t class_code, bus, slot, func, segment;
    struct Bar
    {
        uint64_t address, size;
    } bars[1];
    Operation *op;
};
static pci_device_t *pci_devices[PCI_DEVICE_MAX];
static uint32_t      get_pci_num()
{
    return PCI_DEVICE_MAX;
}

#include "../OpenXJ380/driver/nvme/bios_dma.h"

static uint32_t command;
static unsigned writes;
static bool     ignore;

static uint32_t read_config(unsigned bus, unsigned slot, unsigned fn, unsigned segment, unsigned offset)
{
    assert(bus == 2 && slot == 3 && fn == 1 && segment == 4 && offset == PCI_CONF_COMMAND);
    return command;
}

static void write_config(unsigned bus, unsigned slot, unsigned fn, unsigned segment, unsigned offset, uint32_t value)
{
    assert(read_config(bus, slot, fn, segment, offset) == 0xf9800103);
    assert(value == 0x107); // Preserve command bits without acknowledging sticky status.
    ++writes;
    if (!ignore) command = (command & 0xffff0000U) | value;
}

int main()
{
    constexpr uint64_t bar = 0xf1234000, size = 16384;
    Operation          op{read_config, write_config};
    pci_device_t       dev{0x010802, 2, 3, 1, 4, {{bar, size}}, &op};
    assert(!bios_nvme_enable_dma(bar, size));
    pci_devices[1] = &dev;
    assert(!bios_nvme_enable_dma(bar, size * 2));
    assert(!bios_nvme_enable_dma(bar + 4096, size));
    command = 0xffffffff;
    assert(!bios_nvme_enable_dma(bar, size));
    command = 0x100;
    assert(!bios_nvme_enable_dma(bar, size));
    command        = 0xf9800103;
    pci_devices[2] = &dev;
    assert(!bios_nvme_enable_dma(bar, size));
    pci_devices[2] = nullptr;
    dev.class_code = 0x010601;
    assert(!bios_nvme_enable_dma(bar, size));
    dev.class_code = 0x010802;
    assert(!writes);
    ignore = true;
    assert(!bios_nvme_enable_dma(bar, size) && writes == 1);
    ignore = false;
    assert(bios_nvme_enable_dma(bar, size) && writes == 2);
    assert(bios_nvme_enable_dma(bar, size) && writes == 2);
}
