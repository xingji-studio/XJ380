// SPDX-License-Identifier: Apache-2.0
// Uses the installed libdrm, like KWin's DrmDevice and GpuManager.
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <xf86drm.h>

static int check_device(int fd, const char *path)
{
    struct stat info;
    if (fstat(fd, &info) < 0)
    {
        perror("drm identity: fstat");
        return 2;
    }
    if (!S_ISCHR(info.st_mode) || major(info.st_rdev) != 226 || minor(info.st_rdev) != 0)
    {
        fprintf(stderr, "drm identity: unexpected card type/number: %o %u:%u\n",
                (unsigned)info.st_mode, major(info.st_rdev), minor(info.st_rdev));
        return 2;
    }
    drmDevicePtr device = NULL;
    int status = drmGetDevice2(fd, 0, &device);
    if (status < 0 || !device)
    {
        fprintf(stderr, "drm identity: drmGetDevice2=%d (%s)\n", status, strerror(-status));
        return 3;
    }
    const int primary = 1 << DRM_NODE_PRIMARY;
    if (device->bustype != DRM_BUS_PLATFORM || device->available_nodes != primary ||
        !device->nodes[DRM_NODE_PRIMARY] || strcmp(device->nodes[DRM_NODE_PRIMARY], path) ||
        !device->businfo.platform || strcmp(device->businfo.platform->fullname, "xj380-kms"))
    {
        fprintf(stderr, "drm identity: unexpected bus=%d nodes=0x%x\n", device->bustype, device->available_nodes);
        drmFreeDevice(&device);
        return 4;
    }
    drmDevicePtr devices[8] = {0};
    int count = drmGetDevices2(0, devices, 8);
    int matched = 0;
    for (int i = 0; i < count; ++i)
        if (devices[i] && drmDevicesEqual(device, devices[i]) == 1) ++matched;
    if (count > 0) drmFreeDevices(devices, count);
    drmFreeDevice(&device);
    if (matched != 1)
    {
        fprintf(stderr, "drm identity: drmGetDevices2=%d compatible=%d\n", count, matched);
        return 5;
    }
    printf("drm identity: card0 226:0 platform=xj380-kms enumeration matched\n");
    return 0;
}

int main(void)
{
    const char *path = "/dev/dri/card0";
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0)
    {
        perror("drm identity: open card0");
        return 1;
    }
    int result = check_device(fd, path);
    close(fd);
    return result;
}
