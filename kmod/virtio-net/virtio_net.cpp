#include "virtio_net.h"

extern "C" {
#include "../../include/netdev.h"
#include "../../include/pci/pci.h"
#include "../../include/proto.hpp"
}

static virtio_net_device_t *g_virtio_net_devices[8];
static uint32_t g_virtio_net_device_count;

static inline void vio_out8(virtio_net_device_t *dev, uint16_t reg, uint8_t value) {
    uint16_t port = dev->io_base + reg;
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline void vio_out16(virtio_net_device_t *dev, uint16_t reg, uint16_t value) {
    uint16_t port = dev->io_base + reg;
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port));
}

static inline void vio_out32(virtio_net_device_t *dev, uint16_t reg, uint32_t value) {
    uint16_t port = dev->io_base + reg;
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t vio_in8(virtio_net_device_t *dev, uint16_t reg) {
    uint8_t value;
    uint16_t port = dev->io_base + reg;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline uint16_t vio_in16(virtio_net_device_t *dev, uint16_t reg) {
    uint16_t value;
    uint16_t port = dev->io_base + reg;
    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline uint32_t vio_in32(virtio_net_device_t *dev, uint16_t reg) {
    uint32_t value;
    uint16_t port = dev->io_base + reg;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static void *vio_dma_alloc(size_t bytes, uint64_t *phys_out) {
    size_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t phys = alloc_frames_dma32(pages);
    if (phys == 0) return NULL;
    void *virt = phys_to_virt(phys);
    memset(virt, 0, pages * PAGE_SIZE);
    if (phys_out != NULL) *phys_out = phys;
    return virt;
}

static bool virtio_setup_queue(virtio_net_device_t *dev, virtio_net_queue_t *queue, uint16_t index) {
    vio_out16(dev, VIRTIO_PCI_QUEUE_SEL, index);
    uint16_t size = vio_in16(dev, VIRTIO_PCI_QUEUE_NUM);
    if (size == 0) return false;
    if (size > VIRTIO_NET_QUEUE_SIZE) size = VIRTIO_NET_QUEUE_SIZE;
    queue->queue_size = size;

    size_t desc_bytes = sizeof(virtq_desc_t) * size;
    size_t avail_bytes = sizeof(uint16_t) * (2 + size);
    size_t used_offset = (desc_bytes + avail_bytes + VIRTIO_NET_QUEUE_ALIGN - 1) & ~(VIRTIO_NET_QUEUE_ALIGN - 1);
    size_t queue_bytes = used_offset + sizeof(uint16_t) * 2 + sizeof(virtq_used_elem_t) * size;
    uint64_t phys = 0;
    uint8_t *memory = (uint8_t *)vio_dma_alloc(queue_bytes, &phys);
    if (memory == NULL || phys > 0xffffffffULL) return false;
    queue->phys = phys;
    queue->desc = (virtq_desc_t *)memory;
    queue->avail = (virtq_avail_t *)(memory + desc_bytes);
    queue->used = (virtq_used_t *)(memory + used_offset);
    queue->last_used = 0;

    for (uint16_t i = 0; i < size; ++i) {
        queue->buffers[i] = (uint8_t *)vio_dma_alloc(VIRTIO_NET_BUFFER_SIZE, &queue->buffer_phys[i]);
        if (queue->buffers[i] == NULL || queue->buffer_phys[i] > 0xffffffffULL) return false;
        queue->desc[i].addr = queue->buffer_phys[i];
        queue->desc[i].len = VIRTIO_NET_BUFFER_SIZE;
        queue->desc[i].flags = 0;
        queue->desc[i].next = 0;
    }
    vio_out32(dev, VIRTIO_PCI_QUEUE_PFN, (uint32_t)(phys >> 12));
    return true;
}

static int virtio_net_init(virtio_net_device_t *dev) {
    vio_out8(dev, VIRTIO_PCI_STATUS, 0);
    vio_out8(dev, VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE);
    vio_out8(dev, VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);
    dev->host_features = vio_in32(dev, VIRTIO_PCI_HOST_FEATURES);
    uint32_t guest_features = dev->host_features & VIRTIO_NET_F_MAC;
    vio_out32(dev, VIRTIO_PCI_GUEST_FEATURES, guest_features);
    if (!virtio_setup_queue(dev, &dev->rx, 0) || !virtio_setup_queue(dev, &dev->tx, 1)) return -1;

    for (uint16_t i = 0; i < dev->rx.queue_size; ++i) {
        dev->rx.desc[i].flags = 2;
        dev->rx.desc[i].len = VIRTIO_NET_BUFFER_SIZE;
        dev->rx.avail->ring[i] = i;
    }
    dev->rx.avail->idx = dev->rx.queue_size;
    vio_out16(dev, VIRTIO_PCI_QUEUE_NOTIFY, 0);
    if ((dev->host_features & VIRTIO_NET_F_MAC) != 0) {
        for (uint32_t i = 0; i < sizeof(dev->mac); ++i) dev->mac[i] = vio_in8(dev, VIRTIO_PCI_CONFIG + i);
    } else {
        dev->mac[0] = 0x02; dev->mac[1] = 0x58; dev->mac[2] = 0x4a;
        dev->mac[3] = (uint8_t)dev->io_base; dev->mac[4] = (uint8_t)(dev->io_base >> 8); dev->mac[5] = 1;
    }
    vio_out8(dev, VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_DRIVER_OK);
    return 0;
}

static int virtio_net_send(void *opaque, void *data, uint32_t len) {
    virtio_net_device_t *dev = (virtio_net_device_t *)opaque;
    if (dev == NULL || data == NULL || len == 0 || len + sizeof(virtio_net_hdr_t) > VIRTIO_NET_BUFFER_SIZE) return -1;
    virtio_net_queue_t *q = &dev->tx;
    uint16_t slot = q->avail->idx % q->queue_size;
    virtio_net_hdr_t *hdr = (virtio_net_hdr_t *)q->buffers[slot];
    memset(hdr, 0, sizeof(*hdr));
    memcpy((uint8_t *)hdr + sizeof(*hdr), data, len);
    q->desc[slot].addr = q->buffer_phys[slot];
    q->desc[slot].len = sizeof(*hdr) + len;
    q->desc[slot].flags = 0;
    q->avail->ring[slot] = slot;
    __asm__ volatile("sfence" ::: "memory");
    q->avail->idx++;
    vio_out16(dev, VIRTIO_PCI_QUEUE_NOTIFY, 1);
    uint64_t start = nanoTime();
    while (q->last_used == q->used->idx) {
        if (nanoTime() - start > 100000000ULL) return -1;
        __asm__ volatile("pause" ::: "memory");
    }
    q->last_used++;
    return (int)len;
}

static int virtio_net_receive(void *opaque, void *buffer, uint32_t buffer_size) {
    virtio_net_device_t *dev = (virtio_net_device_t *)opaque;
    if (dev == NULL || buffer == NULL || buffer_size == 0) return -1;
    virtio_net_queue_t *q = &dev->rx;
    if (q->last_used == q->used->idx) return 0;
    uint16_t slot = (uint16_t)(q->used->ring[q->last_used % q->queue_size].id % q->queue_size);
    uint32_t len = q->used->ring[q->last_used % q->queue_size].len;
    uint32_t payload = len > sizeof(virtio_net_hdr_t) ? len - sizeof(virtio_net_hdr_t) : 0;
    if (payload > buffer_size) payload = buffer_size;
    memcpy(buffer, q->buffers[slot] + sizeof(virtio_net_hdr_t), payload);
    q->desc[slot].flags = 2;
    q->desc[slot].len = VIRTIO_NET_BUFFER_SIZE;
    q->avail->ring[q->avail->idx % q->queue_size] = slot;
    q->avail->idx++;
    q->last_used++;
    __asm__ volatile("sfence" ::: "memory");
    vio_out16(dev, VIRTIO_PCI_QUEUE_NOTIFY, 0);
    return (int)payload;
}

static void virtio_net_probe(pci_device_t *pci_dev) {
    if (pci_dev == NULL || pci_dev->vendor_id != VIRTIO_VENDOR_ID ||
        (pci_dev->device_id != VIRTIO_NET_LEGACY_DEVICE_ID && pci_dev->device_id != VIRTIO_NET_DEVICE_ID + 0x1040)) return;
    if (pci_dev->bars[0].mmio || pci_dev->bars[0].address > 0xffff) {
        printk("virtio-net: unsupported BAR0 (requires legacy I/O transport)\n");
        return;
    }
    uint32_t command = pci_read_command(pci_dev, PCI_CONF_COMMAND);
    pci_write_command(pci_dev, PCI_CONF_COMMAND, command | PCI_COMMAND_IO | PCI_COMMAND_MASTER);
    virtio_net_device_t *dev = (virtio_net_device_t *)calloc(1, sizeof(*dev));
    if (dev == NULL) return;
    dev->io_base = (uint16_t)pci_dev->bars[0].address;
    if (virtio_net_init(dev) != 0) {
        vio_out8(dev, VIRTIO_PCI_STATUS, VIRTIO_STATUS_FAILED);
        free(dev);
        return;
    }
    printk("virtio-net: %02x:%02x.%u MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
           pci_dev->bus, pci_dev->slot, pci_dev->func, dev->mac[0], dev->mac[1], dev->mac[2], dev->mac[3], dev->mac[4], dev->mac[5]);
    if (g_virtio_net_device_count < 8) g_virtio_net_devices[g_virtio_net_device_count++] = dev;
    regist_netdev(dev, dev->mac, VIRTIO_NET_MTU, virtio_net_send, virtio_net_receive);
}

extern "C" __attribute__((used)) __attribute__((visibility("default"))) int dlmain(void) {
    pci_device_t *devices[PCI_DEVICE_MAX];
    uint32_t count = 0;
    pci_find_class_n(devices, &count, 0x020000);
    for (uint32_t i = 0; i < count; ++i) virtio_net_probe(devices[i]);
    return g_virtio_net_device_count != 0 ? 0 : -ENODEV;
}
