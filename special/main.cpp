#include <net/xnet_provider.h>
#include <input_method.h>
#include "../OpenXJ380/kernel/build_settings.h"
#include "../kernel/build_config.h"
#include <ahci/ahci.h>
#include <cpu/regio.h>
#include <cpu/idle.h>
#include <device.h>
#include <cpu/fsgsbase.h>
#include <console.h>
#include <dlinker.h>
#include <efi/boot.h>
#include <efi/efi.h>
#include <efi/fbc.h>
#include <fs/fatfs/fatfs.h>
#include <fs/ext4/ext4.h>
#include <fs/partition.h>
#include <fs/vfs/devfs.h>
#include <fs/vfs/vfs.h>
#include <graphics/GOP.hpp>
#include <graphics/sheet.h>
#include <font.h>
#include <hda/hda.h>
#include <hda/pcspk.h>
#include <krlibc.h>
#include <mm/alloc/alloc.h>
#include <mm/frame.h>
#include <nvme/nvme.h>
#include <openxj380/socket.h>
#include <openxj380/syscall.h>
#include <pci/pci.h>
#include <rng.h>
#include <pipe.h>
#include <power.h>
#include <proto.hpp>
#include <pty.h>
#include <ps2/keyboard.h>
#include <ps2/mouse.h>
#include <rtc.h>
#include <serial_overlay.h>
#include <sb16.h>
#include <audio_backend.h>
#include <syscall/signal.h>
#include <syscall/syscall.h>
#include <task/pcb.h>
#include <task/scheduler.h>
#include <user/runfile.h>
#include <user/settings.h>
#include <user/info_register.h>
#include <hda/vsound.h>
#include <hda/hda.h>
#include <installer_mode.h>
#include <installer/jobs.h>
#include <installer/context.h>
#include <errno.h>
#include <clipboard.h>
#include <audio.h>

const FrameBufferConfig *fbc_addr;

extern volatile int  scheduler_is_ready;
extern XSK_SMP_INFO *xsi;
#define NULL 0
uint64_t *saved_mtrrs;
void     *temp_stack[MAX_CPU_NUM];
bool      no_interrupt = false;

static OpenXJ380MouseInterruptHook g_openxj380_mouse_hook = NULL;
static OpenXJ380KeyboardInterruptHook g_openxj380_keyboard_hook = NULL;
static OpenXJ380SyscallHook g_openxj380_syscall_hook = NULL;
static OpenXJ380ProcessExitHook g_openxj380_process_exit_hook = NULL;
extern EFI_SYSTEM_TABLE *EFI_ST;
extern BOOT_CONFIG *EFI_BC;

extern "C" int OpenXJ380Socket_RegisterMouseHook(OpenXJ380MouseInterruptHook hook)
{
    if (hook == NULL) return -1;
    OpenXJ380MouseInterruptHook expected = NULL;
    return __atomic_compare_exchange_n(&g_openxj380_mouse_hook, &expected, hook, false, __ATOMIC_RELEASE,
                                       __ATOMIC_RELAXED)
               ? 0
               : -1;
}

extern "C" int OpenXJ380Socket_RegisterKeyboardHook(OpenXJ380KeyboardInterruptHook hook)
{
    if (hook == NULL) return -1;
    OpenXJ380KeyboardInterruptHook expected = NULL;
    return __atomic_compare_exchange_n(&g_openxj380_keyboard_hook, &expected, hook, false, __ATOMIC_RELEASE,
                                       __ATOMIC_RELAXED)
               ? 0
               : -1;
}

extern "C" void OpenXJ380Socket_UnregisterMouseHook(OpenXJ380MouseInterruptHook hook)
{
    OpenXJ380MouseInterruptHook expected = hook;
    __atomic_compare_exchange_n(&g_openxj380_mouse_hook, &expected, NULL, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

extern "C" void OpenXJ380Socket_UnregisterKeyboardHook(OpenXJ380KeyboardInterruptHook hook)
{
    OpenXJ380KeyboardInterruptHook expected = hook;
    __atomic_compare_exchange_n(&g_openxj380_keyboard_hook, &expected, NULL, false, __ATOMIC_RELEASE,
                                __ATOMIC_RELAXED);
}

extern "C" bool OpenXJ380Socket_MouseInterrupte(const OpenXJ380MouseInterruptInfo *event)
{
    OpenXJ380MouseInterruptHook hook = __atomic_load_n(&g_openxj380_mouse_hook, __ATOMIC_ACQUIRE);
    return hook != NULL && event != NULL && hook(event);
}

extern "C" bool OpenXJ380Socket_KeyboardInterrupt(const OpenXJ380KeyboardInterruptInfo *event)
{
    OpenXJ380KeyboardInterruptHook hook = __atomic_load_n(&g_openxj380_keyboard_hook, __ATOMIC_ACQUIRE);
    return hook != NULL && event != NULL && hook(event);
}

extern "C" const void *OpenXJ380Socket_FramebufferConfig()
{
    return fbc_addr;
}

extern "C" uint64_t OpenXJ380Socket_PowerAction(uint64_t action)
{
    if (EFI_ST == NULL || EFI_BC == NULL) return (uint64_t)-1;
    if (action == XPOWER_REBOOT) power_reboot(EFI_ST, EFI_BC);
    if (action == XPOWER_SHUTDOWN) power_shutdown(EFI_ST, EFI_BC);
    return (uint64_t)-1;
}

extern "C" int OpenXJ380Socket_RegisterSyscallHook(OpenXJ380SyscallHook hook)
{
    if (hook == NULL) return -1;
    OpenXJ380SyscallHook expected = NULL;
    return __atomic_compare_exchange_n(&g_openxj380_syscall_hook, &expected, hook, false, __ATOMIC_RELEASE,
                                       __ATOMIC_RELAXED)
               ? 0
               : -1;
}

extern "C" void OpenXJ380Socket_UnregisterSyscallHook(OpenXJ380SyscallHook hook)
{
    OpenXJ380SyscallHook expected = hook;
    __atomic_compare_exchange_n(&g_openxj380_syscall_hook, &expected, NULL, false, __ATOMIC_RELEASE,
                                __ATOMIC_RELAXED);
}

extern "C" bool OpenXJ380Socket_DispatchSyscall(uint64_t syscall_number, struct X64_REGS *regs)
{
    OpenXJ380SyscallHook hook = __atomic_load_n(&g_openxj380_syscall_hook, __ATOMIC_ACQUIRE);
    return hook != NULL && regs != NULL && hook(syscall_number, regs);
}

extern "C" int OpenXJ380Socket_RegisterProcessExitHook(OpenXJ380ProcessExitHook hook)
{
    if (hook == NULL) return -1;
    OpenXJ380ProcessExitHook expected = NULL;
    return __atomic_compare_exchange_n(&g_openxj380_process_exit_hook, &expected, hook, false, __ATOMIC_RELEASE,
                                       __ATOMIC_RELAXED)
               ? 0
               : -1;
}

extern "C" void OpenXJ380Socket_UnregisterProcessExitHook(OpenXJ380ProcessExitHook hook)
{
    OpenXJ380ProcessExitHook expected = hook;
    __atomic_compare_exchange_n(&g_openxj380_process_exit_hook, &expected, NULL, false, __ATOMIC_RELEASE,
                                __ATOMIC_RELAXED);
}

extern "C" void OpenXJ380Socket_NotifyProcessExit(void *process)
{
    if (process != NULL) clipboard_process_exit((pcb_t)process);
    if (process != NULL) audio_process_exit((pcb_t)process);
    OpenXJ380ProcessExitHook hook = __atomic_load_n(&g_openxj380_process_exit_hook, __ATOMIC_ACQUIRE);
    if (hook != NULL && process != NULL) hook(process);
}

EXPORT_SYMBOL(OpenXJ380Socket_RegisterMouseHook);
EXPORT_SYMBOL(OpenXJ380Socket_RegisterKeyboardHook);
EXPORT_SYMBOL(OpenXJ380Socket_MouseInterrupte);
EXPORT_SYMBOL(OpenXJ380Socket_KeyboardInterrupt);
EXPORT_SYMBOL(OpenXJ380Socket_UnregisterMouseHook);
EXPORT_SYMBOL(OpenXJ380Socket_UnregisterKeyboardHook);
EXPORT_SYMBOL(OpenXJ380Socket_FramebufferConfig);
EXPORT_SYMBOL(OpenXJ380Socket_PowerAction);
EXPORT_SYMBOL(OpenXJ380Socket_RegisterSyscallHook);
EXPORT_SYMBOL(OpenXJ380Socket_UnregisterSyscallHook);
EXPORT_SYMBOL(OpenXJ380Socket_RegisterProcessExitHook);
EXPORT_SYMBOL(OpenXJ380Socket_UnregisterProcessExitHook);
EXPORT_SYMBOL(OpenXJ380Socket_NotifyProcessExit);

extern bool allow_to_flush;
extern void ahci_set_accel(bool enabled);
extern bool ahci_is_qemu_environment();
extern BOOT_CONFIG *EFI_BC;

extern UserInfo *current_user;

static char busybox_alias_applets[][16] = {
    "[",       "[[",      "ash",      "awk",      "basename", "cat",      "chmod",   "chgrp",
    "chown",   "clear",   "cmp",      "cp",       "cut",      "date",     "dd",      "df",
    "dirname", "dmesg",   "du",       "echo",     "egrep",    "env",      "false",   "fgrep",
    "find",    "free",    "grep",     "gunzip",   "gzip",     "head",     "hexdump", "hostname",
    "id",      "ifconfig","install",  "ip",       "kill",     "killall",  "less",    "ln",
    "ls",
    "mkdir",   "more",    "mount",    "mv",       "nc",       "netstat",  "nslookup","od",
    "pgrep",   "pidof",   "ping",     "pkill",    "printenv", "printf",   "ps",      "pwd",
    "readlink","realpath","reset",    "rm",       "rmdir",    "route",    "sed",     "sh",
    "sleep",   "sort",    "stat",     "stty",     "sync",     "tail",     "tar",     "test",
    "top",     "touch",   "tr",       "true",     "tty",      "umount",   "uname",   "uniq",
    "unzip",   "uptime",  "usleep",   "vi",       "wc",       "which",   "whoami",
    "xargs",   "xxd",     "zcat",     NULL,
};//暴力枚举这一块，好像只能这么做了
  //Maybe we can try to load this applet when vfs inited.

static void load_busybox_alias_applets()
{
    if (current_user == NULL) return;

    char setfile_path[256];
    memset(setfile_path, 0, 256);
    strcat(setfile_path, "/etc/busybox/alias/applets.dat");
    vfs_node_t vfp = vfs_open(setfile_path);
    if (!vfp) return;
    char tmp[1024];
    if (vfp->size >= sizeof(tmp))
    {
        vfs_close(vfp);
        return;
    }
    vfs_read(vfp, tmp, 0, vfp->size);
    char alias[8];
    memset(alias, 0, 8);
    int applet_index = 0, alias_index = 0;
    const int applet_count = sizeof(busybox_alias_applets) / sizeof(busybox_alias_applets[0]);
    for (uint64_t i = 0; i < vfp->size && applet_index < applet_count - 1; i++)
    {
        if (tmp[i] == ',')
        {
            strcpy(busybox_alias_applets[applet_index], alias);
            applet_index++;
            alias_index = 0;
            memset(alias, 0, sizeof(alias));
            continue;
        }
        if (alias_index < sizeof(alias) - 1) alias[alias_index++] = tmp[i];
    }
    if (alias_index > 0 && applet_index < applet_count - 1) strcpy(busybox_alias_applets[applet_index], alias);

    vfs_close(vfp);
}

static const char *busybox_binary_path = "/apps/busybox/busybox";

static void setup_xbps_vfs_aliases()
{
    static const char *xbps_void_key_alias =
        "/var/db/xbps/keys/60:ae:0c:d6:f0:95:17:80:bc:93:46:7a:89:af:a3:2d.plist";
    static const char *xbps_void_key_target =
        "/var/db/xbps/keys/60_ae_0c_d6_f0_95_17_80_bc_93_46_7a_89_af_a3_2d.plist";

    if (vfs_register_alias(xbps_void_key_alias, xbps_void_key_target) == EOK)
    {
        write_serial_fmt("[xbps-debug] key alias %s -> %s\n", xbps_void_key_alias, xbps_void_key_target);
    }
}

static void setup_busybox_vfs_aliases()
{
    const char *prefixes[] = {"/apps", "/bin", NULL};
    for (int p = 0; prefixes[p] != NULL; p++)
    {
        for (int i = 0; busybox_alias_applets[i][0] != '\0'; i++)
        {
            char alias_path[128];
            snprintf(alias_path, sizeof(alias_path), "%s/%s", prefixes[p], busybox_alias_applets[i]);
            if (vfs_register_alias(alias_path, busybox_binary_path) == EOK)
            {
                write_serial_fmt("[busybox-debug] busybox alias %s -> %s\n", alias_path, busybox_binary_path);
            }
        }
    }
}

void init_cpu()
{
    __asm__ __volatile__("movq %%cr0, %%rax\n\t"
                         "and $0xFFF3, %%ax	\n\t" // clear coprocessor emulation CR0.EM and CR0.TS
                         "or $0x2, %%ax\n\t"      // set coprocessor monitoring  CR0.MP
                         "movq %%rax, %%cr0\n\t"
                         "movq %%cr4, %%rax\n\t"
                         "or $(3 << 9), %%ax\n\t" // set CR4.OSFXSR and CR4.OSXMMEXCPT at the same time
                         "movq %%rax, %%cr4\n\t" ::
                             : "rax");

    uint32_t eax = 0;
    uint32_t ebx = 0;
    uint32_t ecx = 0;
    uint32_t edx = 0;
    __asm__ __volatile__("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
    if (ecx & (1U << 26))
    {
        uint64_t cr4 = 0;
        __asm__ __volatile__("movq %%cr4, %0" : "=r"(cr4));
        cr4 |= (1ULL << 18); // CR4.OSXSAVE: allow xgetbv/xsetbv/xsave in user-visible CPU feature paths.
        __asm__ __volatile__("movq %0, %%cr4" ::"r"(cr4) : "memory");

        uint32_t xcr0_lo = 0x3; // x87 + SSE only; context switching still uses fxsave/fxrstor.
        uint32_t xcr0_hi = 0;
        __asm__ __volatile__("xsetbv" ::"c"(0), "a"(xcr0_lo), "d"(xcr0_hi) : "memory");
    }

    if (has_fsgsbase())
    {
        uint64_t cr4 = 0;
        __asm__ __volatile__("movq %%cr4, %0" : "=r"(cr4));
        cr4 |= (1ULL << 16);
        __asm__ __volatile__("movq %0, %%cr4" ::"r"(cr4) : "memory");
        read_fsbase  = rdfsbase;
        write_fsbase = wrfsbase;
        read_gsbase  = rdgsbase;
        write_gsbase = wrgsbase;
    }
}

static constexpr uint64_t KERNEL_HEAP_EXTEND_CHUNK = 64UL * 1024UL * 1024UL;
static constexpr uint64_t KERNEL_HEAP_MAX_BYTES    = 2048UL * 1024UL * 1024UL;

static uint64_t kernel_heap_mapped_bytes = 0;
static spin_t   kernel_heap_extend_lock  = SPIN_INIT;
static bool     kernel_heap_initialized  = false;

static uint64_t align_up_u64(uint64_t value, uint64_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

void init_heap()
{
    page_map_range_to_random(get_kernel_pagedir(), KERNEL_HEAP_BASE, KERNEL_HEAP_BYTES, KERNEL_PTE_FLAGS);
    memset((void *)KERNEL_HEAP_BASE, 0, KERNEL_HEAP_BYTES);
    heap_init((uint8_t *)KERNEL_HEAP_BASE, KERNEL_HEAP_BYTES);
    kernel_heap_mapped_bytes = KERNEL_HEAP_BYTES;
    kernel_heap_initialized  = true;
}

bool kernel_heap_ready()
{
    return kernel_heap_initialized;
}

bool kernel_heap_extend(size_t min_bytes)
{
    if (!kernel_heap_initialized) return false;

    uint64_t extend_bytes = align_up_u64((uint64_t)min_bytes, PAGE_SIZE);
    if (extend_bytes < KERNEL_HEAP_EXTEND_CHUNK) extend_bytes = KERNEL_HEAP_EXTEND_CHUNK;

    spin_lock(&kernel_heap_extend_lock);

    if (kernel_heap_mapped_bytes + extend_bytes > KERNEL_HEAP_MAX_BYTES)
    {
        spin_unlock(&kernel_heap_extend_lock);
        write_serial_string("Kernel heap extend refused: limit reached.\n");
        return false;
    }

    uint64_t extend_base = KERNEL_HEAP_BASE + kernel_heap_mapped_bytes;
    uint64_t mapped      = 0;
    for (; mapped < extend_bytes; mapped += PAGE_SIZE)
    {
        uint64_t frame = alloc_frames(1);
        if (frame == 0)
        {
            unmap_page_range(get_kernel_pagedir(), extend_base, mapped);
            spin_unlock(&kernel_heap_extend_lock);
            write_serial_string("Kernel heap extend failed: cannot allocate frames.\n");
            return false;
        }
        memset(phys_to_virt(frame), 0, PAGE_SIZE);
        page_map_to(get_kernel_pagedir(), extend_base + mapped, frame, KERNEL_PTE_FLAGS | PTE_FRAME_ALLOCATED);
    }
    memset((void *)extend_base, 0, extend_bytes);

    bool ok = heap_extend((uint8_t *)extend_base, extend_bytes);
    if (ok)
    {
        kernel_heap_mapped_bytes += extend_bytes;
        write_serial_string("Kernel heap extended by ");
        write_serial_dec(extend_bytes / 1024 / 1024);
        write_serial_string(" MiB, total ");
        write_serial_dec(kernel_heap_mapped_bytes / 1024 / 1024);
        write_serial_string(" MiB.\n");
    }
    else
    {
        unmap_page_range(get_kernel_pagedir(), extend_base, extend_bytes);
        write_serial_string("Kernel heap extend failed.\n");
    }

    spin_unlock(&kernel_heap_extend_lock);
    return ok;
}

extern void     nvme_setup();
#if CONFIG_KERNEL_BUILTIN_XHCI
extern int      xhci_setup();
extern void     xhci_start_workers();
#endif
extern void     mount_root();
extern void     stdio_init();
extern int      socketfs_setup();
extern void     procfs_setup();
extern int      dnsfs_setup();
extern int      nmfs_setup();
extern int      tmpfs_setup();
EFI_SYSTEM_TABLE *EFI_ST;
BOOT_CONFIG *EFI_BC;
static BOOT_CONFIG g_kernel_boot_config;

extern const uint8_t _binary___graphics_logo_xj380_2_png_start;
extern const uint8_t _binary___graphics_logo_xj380_2_png_end;
extern "C" unsigned char *stbi_load_from_memory(const unsigned char *buffer, int len, int *x, int *y,
                                                 int *channels_in_file, int desired_channels);
extern "C" void           stbi_image_free(void *retval_from_stbi_load);
extern "C" int            stbir_resize_uint8(const unsigned char *input_pixels, int input_w, int input_h,
                                             int input_stride_in_bytes, unsigned char *output_pixels, int output_w,
                                             int output_h, int output_stride_in_bytes, int num_channels);

static void draw_boot_progress_logo(const FrameBufferConfig &fbc)
{
    // 早期启动阶段（KernelMain 进度条）显示真实 XJ380 Logo
    rect(fbc, 0, 0, (int)fbc.horizontal_resolution, (int)fbc.vertical_resolution, {0x0d, 0x13, 0x24});

    const unsigned char *png      = (const unsigned char *)&_binary___graphics_logo_xj380_2_png_start;
    const unsigned char *png_end  = (const unsigned char *)&_binary___graphics_logo_xj380_2_png_end;
    size_t               png_bytes = (size_t)(png_end - png);
    if (png_bytes == 0) {
        WriteString(fbc, ((int)fbc.horizontal_resolution - 40) / 2, ((int)fbc.vertical_resolution - 16) / 2,
                    "XJ380", {0xff, 0xff, 0xff});
        return;
    }

    int src_w = 0, src_h = 0, src_c = 0;
    unsigned char *src_rgba = stbi_load_from_memory(png, (int)png_bytes, &src_w, &src_h, &src_c, 4);
    if (src_rgba == NULL || src_w <= 0 || src_h <= 0) {
        if (src_rgba) stbi_image_free(src_rgba);
        WriteString(fbc, ((int)fbc.horizontal_resolution - 40) / 2, ((int)fbc.vertical_resolution - 16) / 2,
                    "XJ380", {0xff, 0xff, 0xff});
        return;
    }

    int logo_w = (int)(fbc.horizontal_resolution * 0.30f);
    if (logo_w < 180) logo_w = 180;
    if (logo_w > 520) logo_w = 520;
    int logo_h = (int)(((int64_t)logo_w * src_h) / src_w);

    int logo_x = ((int)fbc.horizontal_resolution - logo_w) / 2;
    int logo_y = ((int)fbc.vertical_resolution - logo_h) / 2 - 8;
    if (logo_y < 16) logo_y = 16;

    unsigned char *blit_rgba = src_rgba;
    if (logo_w != src_w || logo_h != src_h) {
        unsigned char *scaled = (unsigned char *)malloc((size_t)logo_w * logo_h * 4);
        if (scaled != NULL &&
            stbir_resize_uint8(src_rgba, src_w, src_h, 0, scaled, logo_w, logo_h, 0, 4) != 0) {
            blit_rgba = scaled;
        } else if (scaled != NULL) {
            free(scaled);
            logo_w = src_w;
            logo_h = src_h;
            logo_x = ((int)fbc.horizontal_resolution - logo_w) / 2;
            logo_y = ((int)fbc.vertical_resolution - logo_h) / 2 - 8;
            if (logo_y < 16) logo_y = 16;
        }
    }

    for (int y = 0; y < logo_h; ++y)
    {
        int dst_y = logo_y + y;
        if (dst_y < 0 || dst_y >= (int)fbc.vertical_resolution) continue;
        for (int x = 0; x < logo_w; ++x)
        {
            int dst_x = logo_x + x;
            if (dst_x < 0 || dst_x >= (int)fbc.horizontal_resolution) continue;

            const uint8_t *src = &blit_rgba[(y * logo_w + x) * 4];
            uint8_t        sa  = src[3];
            if (sa == 0) continue;

            uint8_t *dst = PixelAt(dst_x, dst_y, fbc);
            uint8_t  dr, dg, db;
            if (fbc.pixel_format == PixelFormat::kRGBR) {
                dr = dst[0];
                dg = dst[1];
                db = dst[2];
            } else {
                db = dst[0];
                dg = dst[1];
                dr = dst[2];
            }

            uint8_t nr = (uint8_t)(((uint16_t)src[0] * sa + (uint16_t)dr * (255 - sa)) / 255);
            uint8_t ng = (uint8_t)(((uint16_t)src[1] * sa + (uint16_t)dg * (255 - sa)) / 255);
            uint8_t nb = (uint8_t)(((uint16_t)src[2] * sa + (uint16_t)db * (255 - sa)) / 255);

            if (fbc.pixel_format == PixelFormat::kRGBR) {
                dst[0] = nr;
                dst[1] = ng;
                dst[2] = nb;
            } else {
                dst[0] = nb;
                dst[1] = ng;
                dst[2] = nr;
            }
        }
    }

    if (blit_rgba != src_rgba) free(blit_rgba);
    stbi_image_free(src_rgba);

    WriteString(fbc, ((int)fbc.horizontal_resolution - 88) / 2, logo_y + logo_h + 14, "Starting...",
                {0xb4, 0xc2, 0xdd});
}

static void installer_boot_require(int result, const char *phase)
{
    if (result >= 0) return;
    write_serial_fmt("installer: %s failed=%d; no system-root fallback\n", phase, result);
    // A CLI/HLT safety stop is reported by VMware as a disabled guest CPU.
    // Replace the splash first so the actual failure remains visible. This
    // bootstrap framebuffer path uses the built-in ASCII font, without VFS,
    // allocation or compositor locks; the normal graphics worker is not live.
    if (fbc_addr && fbc_addr->horizontal_resolution >= 640 && fbc_addr->vertical_resolution >= 240)
    {
        rect(*fbc_addr, 0, 80, int(fbc_addr->horizontal_resolution), 144, {0x74, 0x1b, 0x25});
        WriteString(*fbc_addr, 24, 100, "Installer startup failed", {0xff, 0xff, 0xff});
        char detail[160];
        sprintf(detail, "Stage: %.80s   error: %d", phase, result);
        WriteString(*fbc_addr, 24, 132, detail, {0xff, 0xff, 0xff});
        WriteString(*fbc_addr, 24, 164, "Startup stopped safely. See the serial log for details.",
                    {0xff, 0xff, 0xff});
    }
    for (;;) __asm__ volatile("cli; hlt" ::: "memory");
}

static void installer_check_mount(const char *path)
{
    vfs_node_t node = vfs_open(path);
    bool mounted = node && node->is_mount && node->fsid != rootdir->fsid;
    if (node) vfs_close(node);
    installer_boot_require(mounted ? 0 : -ENODEV, path);
}

static int launch_native_installer()
{
    int result = installer::session_activate_native();
    if (result >= 0) result = installer_launch_app_checked();
    if (result < 0) installer::session_revoke_native();
    write_serial_fmt("installer: native user launch result=%d\n", result);
    return result;
}

static int start_installer_graphics()
{
    dlinker_init();
    void *module = dlopen("/system/mod/graphics.sys", RTLD_NOW | RTLD_KERNEL | RTLD_NODELETE);
    if (!module) return -ENOEXEC;
    using Start = int (*)(int (*)());
    auto start = reinterpret_cast<Start>(dlsym(module, "xj380_graphics_start_installer"));
    // Keep a failed/partially initialized module pinned; never reuse its state.
    return start ? start(launch_native_installer) : -ENOEXEC;
}

extern "C" void KernelMain(const FrameBufferConfig &fbc, EFI_SYSTEM_TABLE &SystemTable, const void *BootConfigIn)
{
    // Old bootloaders provide only the legacy prefix, with no extension tail.
    memset(&g_kernel_boot_config, 0, sizeof(g_kernel_boot_config));
    memcpy(&g_kernel_boot_config, BootConfigIn, BOOT_CONFIG_LEGACY_BYTES);
    if ((g_kernel_boot_config.boot_flags & BOOT_FLAG_BOUND_ROOT) != 0)
        memcpy(&g_kernel_boot_config.root_binding, (const unsigned char *)BootConfigIn + BOOT_CONFIG_LEGACY_BYTES,
               sizeof(XJ_ROOT_BINDING));
    if ((g_kernel_boot_config.boot_flags & BOOT_FLAG_INSTALLER_HANDOFF) != 0)
        memcpy(&g_kernel_boot_config.installer_handoff,
               (const unsigned char *)BootConfigIn + __builtin_offsetof(BOOT_CONFIG, installer_handoff),
               sizeof(XJ_INSTALLER_HANDOFF));
    BOOT_CONFIG &BootConfig = g_kernel_boot_config;

    fbc_addr = &fbc;
    console_init(fbc);
    serial_overlay_init(fbc);
    no_interrupt = true;
    disable_intr();
    EFI_ST = &SystemTable;
    EFI_BC = &BootConfig;

    rect(*fbc_addr, 0, 0, int(fbc_addr->horizontal_resolution), 7, {0xe6, 0xe6, 0xe6}); // 开机进度条

    init_cpu();
    init_idt();
    init_gdt();
    init_hpet(BootConfig.HPET);
    init_apic(BootConfig.MADT);
    rect(*fbc_addr, 0, 0, int(fbc_addr->horizontal_resolution) / 10 * 1, 7, {0x00, 0xa2, 0xe8}); // CPU好了来一下

    init_hhdm();
    int installer_boot_status = installer::session_boot_prepare(BootConfig, BootConfigIn);
    if ((BootConfig.boot_flags & BOOT_FLAG_INSTALLER) != 0)
        write_serial_fmt("installer: boot memory proof result=%d\n", installer_boot_status);
    init_frame(BootConfig.MemoryMap);
    init_heap();
    draw_boot_progress_logo(*fbc_addr);
    serial_overlay_redraw();

    rect(*fbc_addr, 0, 0, int(fbc_addr->horizontal_resolution) / 10 * 3, 7, {0x00, 0xa2, 0xe8}); // 内存好了来一下

    write_serial_string("BOOT: device_manager_init begin\n");
    device_manager_init();
    write_serial_string("BOOT: device_manager_init done\n");
    write_serial_string("BOOT: vfs_init begin\n");
    vfs_init();
    write_serial_string("BOOT: vfs_init done\n");
    write_serial_string("BOOT: fatfs_init begin\n");
    fatfs_init();
    ext4fs_init();
    write_serial_string("BOOT: fatfs_init done\n");
    write_serial_string("BOOT: devfs_setup begin\n");
    devfs_setup();
    write_serial_string("BOOT: devfs_setup done\n");

    write_serial_string("BOOT: pci_setup begin\n");
    pci_setup(BootConfig.MCFG);
    write_serial_string("BOOT: pci_setup done\n");
    write_serial_string("BOOT: pci_init begin\n");
    pci_init();
    rng_init();
    write_serial_string("BOOT: pci_init done\n");
    write_serial_fmt("VM hint: %s\n", BootConfig.is_qemu == 1 ? "QEMU/BOCHS" : "generic/VMware/real hardware");
    if (BootConfig.boot_flags != 0) write_serial_fmt("Boot option flags: 0x%llx\n", BootConfig.boot_flags);
    if ((BootConfig.boot_flags & BOOT_FLAG_LAST_KNOWN_GOOD) != 0)
        write_serial_string("BOOT: last known good configuration selected\n");
    ahci_set_environment(BootConfig.is_qemu == 1);
    write_serial_string("BOOT: ahci_setup begin\n");
    ahci_setup();
    write_serial_string("BOOT: ahci_setup done\n");
    ahci_set_accel(false);
    write_serial_string("BOOT: nvme_setup begin\n");
    nvme_setup();
    write_serial_string("BOOT: nvme_setup done\n");

    extern void ide_setup(void);
    write_serial_string("BOOT: ide_setup begin\n");
    ide_setup();
    write_serial_string("BOOT: ide_setup done\n");
#if CONFIG_KERNEL_BUILTIN_XHCI
    write_serial_string("BOOT: xhci_setup begin\n");
    xhci_setup();
    write_serial_string("BOOT: xhci_setup done\n");
#endif
    write_serial_string("BOOT: partition_init begin\n");
    partition_init();
    write_serial_string("BOOT: partition_init done\n");
    // enable_intr();

    // disable_intr();
    // Probe one shared audio output: HDA, ICH AC97, ES1371, then ISA SB16.
    audio_backend_init();

    keyboard_init();
    mouse_init();

    rect(*fbc_addr, 0, 0, int(fbc_addr->horizontal_resolution) / 10 * 5, 7, {0x00, 0xa2, 0xe8}); // 驱动好了来一下

    disable_intr();

    process_setup();

    // 超绝偷懒解法，等有内存管理且在这之前初始化的时候叫我来改
    saved_mtrrs = (uint64_t *)((uint64_t)BootConfig.saved_mtrrs + 0xffff800000000000);
    for (int i = 0; i < MAX_CPU_NUM; ++i)
        temp_stack[i] = BootConfig.temp_stack[i];

    init_smp(BootConfig.MADT);

    const size_t idle_alloc_size = (sizeof(struct thread_control_block) + 15ULL) & ~15ULL;
    tcb_t idle_thread            = (tcb_t)aligned_alloc(16, idle_alloc_size);
    if (idle_thread != NULL) memset(idle_thread, 0, sizeof(struct thread_control_block));
    if (idle_thread == NULL) while (true) { __asm__ volatile("hlt"); }
    idle_thread->task_level   = TASK_IDLE_LEVEL;
    idle_thread->tid          = __atomic_fetch_add(&now_tid, 1, __ATOMIC_SEQ_CST);
    idle_thread->parent_group = kernel_group;
    idle_thread->kernel_stack = get_rsp();
    idle_thread->status       = RUNNING;
    strcpy(idle_thread->name, "idle thread");
    idle_thread->fs           = 0x10;
    idle_thread->fs_base      = 0;
    idle_thread->group_index  = queue_enqueue(kernel_group->thread_queue, idle_thread);
    idle_thread->context0.rsp = get_rsp();
    set_kernel_stack(get_rsp());
    idle_thread->queue_index = queue_enqueue_ref(get_current_cpu()->scheduler_queue, idle_thread, &idle_thread->sched_node);

    idle_thread->str_cwd = "/";
    idle_thread->cwd     = rootdir;
    save_fpu_context(&idle_thread->fpu_context);

    get_current_cpu()->current_task = idle_thread;
    write_kgsbase((uint64_t)get_current_cpu());

    memset(phys_to_virt(get_cr3()), 0, PAGE_SIZE / 2);

#if CONFIG_KERNEL_BUILTIN_XHCI
    xhci_start_workers();
#endif

    rect(*fbc_addr, 0, 0, int(fbc_addr->horizontal_resolution) / 20 * 11, 7, {0x00, 0xa2, 0xe8}); // 多任务好了来一下

    bool installer_mode = false;
    if ((BootConfig.boot_flags & BOOT_FLAG_INSTALLER) != 0)
    {
        if (installer_boot_status == 0)
        {
            installer_boot_status = installer::session_packages_prepare();
            write_serial_fmt("installer: complete package validation result=%d\n", installer_boot_status);
            if (installer_boot_status == 0)
            {
                installer_boot_status = installer::session_source_prepare();
                write_serial_fmt("installer: retained source lifetime result=%d\n", installer_boot_status);
                if (installer_boot_status == 0)
                {
                    installer_boot_status = installer::root_prepare_private();
                    installer::RootStageSnapshot root_stage = {};
                    installer::root_stage_snapshot(&root_stage);
                    write_serial_fmt("installer: private root result=%d entries=%llu bytes=%llu published=%u\n",
                                     installer_boot_status, root_stage.entries, root_stage.data_bytes,
                                     unsigned(root_stage.published));
                    if (installer_boot_status == 0)
                    {
                        installer_boot_status = installer::root_publish_private();
                        installer::root_stage_snapshot(&root_stage);
                        write_serial_fmt("installer: root publication result=%d entries=%llu published=%u\n",
                                         installer_boot_status, root_stage.entries, unsigned(root_stage.published));
                    }
                }
            }
        }
        installer_boot_require(installer_boot_status, "root preparation");
        installer_mode = true;
    }
    if (!installer_mode)
    {
        mount_root();
#if CONFIG_KERNEL_BUSYBOX_ALIASES
        setup_busybox_vfs_aliases();
#endif
        setup_xbps_vfs_aliases();
    }
    if (!installer_root_is_tmpfs_ready()) tmpfs_setup();
    if (installer_mode) installer_boot_require(installer::root_prepare_mountpoint("/pipe"), "pipe mountpoint");
    pipefs_setup();
    if (installer_mode) installer_check_mount("/pipe");
    pty_init();
    fsgsbase_init();
    if (installer_mode) installer_boot_require(installer::root_prepare_mountpoint("/sock"), "socket mountpoint");
    int socket_status = socketfs_setup();
    if (installer_mode)
    {
        installer_boot_require(socket_status, "socket setup");
        installer_check_mount("/sock");
        installer_boot_require(installer::root_prepare_mountpoint("/proc"), "proc mountpoint");
    }
    procfs_setup();
    if (installer_mode) installer_check_mount("/proc");
    // The installer has no network modules or normal-user session services.
    if (!installer_mode)
    {
        dnsfs_setup();
        nmfs_setup();
    }
    stdio_init();

    signal_init();
    init_syscall();
    if (int error = xnet_init()) write_serial_fmt("XNet worker initialization failed: %d\n", error);
    init_message();
    ime_initialize();
    rect(*fbc_addr, 0, 0, int(fbc_addr->horizontal_resolution) / 10 * 6, 7, {0x00, 0xa2, 0xe8}); // 驱动好了来一下

    bool kernel_modules_enabled =
        (BootConfig.boot_flags & (BOOT_FLAG_SAFE_MODE | BOOT_FLAG_DISABLE_KMOD | BOOT_FLAG_INSTALLER)) == 0;
    if (kernel_modules_enabled) {
        module_setup();
        dlinker_init();
        load_all_kernel_module();
    } else {
        write_serial_string("BOOT: kernel modules skipped by boot menu\n");
    }
    rect(*fbc_addr, 0, 0, int(fbc_addr->horizontal_resolution) / 10 * 6, 7, {0x00, 0xa2, 0xe8}); // 驱动好了来一下

    while (true)
    {
        __asm__ volatile("pause");
        if (__atomic_load_n(&scheduler_is_ready, __ATOMIC_ACQUIRE) ==
            __atomic_load_n(&xsi->cpu_count, __ATOMIC_ACQUIRE))
            break;
    }

    audio_init();
    init_reaper();
    // Publish the permanent TX worker after all CPU queues exist. Bootstrap
    // output remains synchronous until this handoff succeeds.
    if (!serial_runtime_start()) write_serial_string("Serial TX worker initialization failed.\n");
    write_serial_string("Process Reaper is ready\n");
    rect(*fbc_addr, 0, 0, int(fbc_addr->horizontal_resolution) / 10 * 7, 7, {0x00, 0xa2, 0xe8}); // 驱动好了来一下

    if (BootConfig.is_qemu == 1) pr_warn("XJ380 is running under the QEMU/BOCHS.\n");

    // create_kernel_thread((void *)tst, NULL, (char *)"1", NULL);
    if ((BootConfig.boot_flags & (BOOT_FLAG_SAFE_MODE | BOOT_FLAG_SAFE_STORAGE_IO)) != 0) {
        write_serial_string("AHCI: keeping conservative IO path by boot menu\n");
    } else if (ahci_is_qemu_environment()) {
        ahci_set_accel(true);
    } else {
        write_serial_string("AHCI: keeping conservative IO path on vmware/real hardware\n");
    }
    if (installer_mode)
    {
        installer_boot_require(start_installer_graphics(), "graphics start");
    }
    else if (!kernel_modules_enabled)
    {
        user_session_use_login();
        create_user_process_from_file((char *)"/apps/system/shell/shell.elf", NULL, NULL);
    }

    // delay_s_hp(60);

    // uint64_t utsk = page_alloc_random(get_current_directory(), 114, PTE_PRESENT | PTE_USER);
    // memcpy((void *)utsk, (void *)test_task, 114);
    // create_user_thread((void *)utsk, NULL, (char *)"test_task2", ugp);


    rect(*fbc_addr, 0, 0, int(fbc_addr->horizontal_resolution) / 10 * 10, 7, {0x00, 0xa2, 0xe8}); // 全都好了来一下

    // Publish runtime IRQ policy before any CPU can dispatch a worker. A
    // pending timer can preempt immediately after STI, before the next store.
    no_interrupt = false;
    scheduler_start();
    open_interrupt;

    // no_interrupt = true;
    // close_interrupt;
    // disable_scheduler();

    // enable_scheduler();
    // open_interrupt;
    // no_interrupt = false;

    while (true)
    {
        cpu_idle_once(no_interrupt);
    }
}
