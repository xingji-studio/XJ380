// SPDX-License-Identifier: Apache-2.0
#include <errno.h>
#include <fs/ext4/ext4.h>
#include <fs/vfs/vfs.h>
#include <krlibc.h>
#include <net/xnet_wifi_provider.h>
#include <power.h>
#include <proto.hpp>
#include <syscall/syscall.h>
#include <task/pcb.h>
#include <task/scheduler.h>

extern void real_mount_root() __asm__("__real__Z10mount_rootv");
void wifi_profile_mount_probe() __asm__("__wrap__Z10mount_rootv");
extern EFI_SYSTEM_TABLE *EFI_ST;
extern BOOT_CONFIG *EFI_BC;

namespace
{
constexpr char DIRECTORY[] = "/config/network";
constexpr char FILE_PATH[] = "/config/network/wifi.conf";
constexpr uint8_t SSID[] = "XJ380 synthetic profile";
constexpr uint8_t PMK[32] = {0xab, 0xcd, 0xef};
constexpr char PROFILE[] = "ssid=XJ380 synthetic profile\n"
                           "psk=abcdef0000000000000000000000000000000000000000000000000000000000\n";

void probe()
{
    auto root = vfs_open("/");
    const bool ext4 = ext4fs_owns_node(root);
    if (root) vfs_close(root);
    auto existing = vfs_open_no_follow(FILE_PATH);
    const char *phase = ext4 ? (existing ? "cold-boot-read-forget" : "ext4-save") : "fat32-reject";
    int result = 0;
    if (existing)
    {
        char data[sizeof(PROFILE) - 1];
        struct stat info = {};
        bool valid = ext4 && !ext4fs_stat(existing, &info) && (info.st_mode & 0777) == 0600 &&
                     !info.st_uid && !info.st_gid && existing->size == sizeof(data) &&
                     vfs_read(existing, data, 0, sizeof(data)) == sizeof(data) && !memcmp(data, PROFILE, sizeof(data));
        result = vfs_close(existing);
        if (!valid) result = -EIO;
        if (!result) result = xnet_wifi_profile_forget();
        if (!result && (existing = vfs_open_no_follow(FILE_PATH)))
        {
            vfs_close(existing);
            result = -EEXIST;
        }
    }
    else
    {
        result = xnet_wifi_profile_save(SSID, sizeof(SSID) - 1, PMK);
        if (!ext4)
        {
            if (result == -EOPNOTSUPP) result = 0;
            else if (!result) result = -EIO;
            if ((existing = vfs_open_no_follow(DIRECTORY)))
            {
                vfs_close(existing);
                result = -EEXIST;
            }
        }
    }
    write_serial_fmt("WIFI_PROFILE_PROBE %s phase=%s result=%d\n", result ? "FAIL" : "PASS", phase, result);
    scheduler_sleep_ns(100000000ULL);
    power_shutdown(EFI_ST, EFI_BC);
}
}

void wifi_profile_mount_probe()
{
    real_mount_root();
    create_kernel_thread(reinterpret_cast<void *>(probe), nullptr, "Wi-Fi persistence probe", nullptr);
}
