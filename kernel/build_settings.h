/*
 * 
 *  XJ380 编译设置头文件
 *  Copyright(C) XINGJI Interactive Software 2017-2026 All rights reserved.
 *
 */

/*

    这是一个冰箱，用来防止代码隔夜变质导致出现玄学bug的情况

*/

/* 

⣿⣿⣿⠟⠛⠛⠻⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⡟⢋⣩⣉⢻⣿⣿
⣿⣿⣿⠀⣿⣶⣕⣈⠹⠿⠿⠿⠿⠟⠛⣛⢋⣰⠣⣿⣿⠀⣿⣿
⣿⣿⣿⡀⣿⣿⣿⣧⢻⣿⣶⣷⣿⣿⣿⣿⣿⣿⠿⠶⡝⠀⣿⣿
⣿⣿⣿⣷⠘⣿⣿⣿⢏⣿⣿⣋⣀⣈⣻⣿⣿⣷⣤⣤⣿⡐⢿⣿
⣿⣿⣿⣿⣆⢩⣝⣫⣾⣿⣿⣿⣿⡟⠿⠿⠦⠀⠸⠿⣻⣿⡄⢻
⣿⣿⣿⣿⣿⡄⢻⣿⣿⣿⣿⣿⣿⣿⣿⣶⣶⣾⣿⣿⣿⣿⠇⣼
⣿⣿⣿⣿⣿⣿⡄⢿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⡟⣰⣿
⣿⣿⣿⣿⣿⣿⠇⣼⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⢀⣿⣿
⣿⣿⣿⣿⣿⠏⢰⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⢸⣿⣿
⣿⣿⣿⣿⠟⣰⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⠀⣿⣿
⣿⣿⣿⠋⣴⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⡄⣿⣿
⣿⣿⠋⣼⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⣿⡇⢸⣿
             POPO猫
          用于辟邪的小猫
 
*/

#pragma once

// If the provider was included first, keep its configuration for this translation unit.
// Only OpenXJ380 defines this guard, so the include below can supply CONFIG_OS_VERSION.
#ifndef _BUILD_SETTINGS_H_

#if __has_include("build_config.h")
#include "build_config.h"
#endif

#ifndef CONFIG_STACK_SIZE
// Default stack size in bytes for kernel-created thread contexts.
#define CONFIG_STACK_SIZE 262144
#endif

#ifndef CONFIG_KERNEL_TASK_STACK_SIZE
// Kernel stack size in bytes for kernel tasks.
#define CONFIG_KERNEL_TASK_STACK_SIZE 1048576
#endif

#ifndef CONFIG_USER_STACK_SIZE
// Initial user stack size in bytes for user processes.
#define CONFIG_USER_STACK_SIZE 16777216
#endif

#ifndef CONFIG_MAX_CPU_NUM
// Maximum CPU slots reserved in per-CPU/SMP data structures.
#define CONFIG_MAX_CPU_NUM 256
#endif

#ifndef CONFIG_KERNEL_HEAP_START
// Virtual base address of the kernel heap.
#define CONFIG_KERNEL_HEAP_START 0xffffc00000000000UL
#endif

#ifndef CONFIG_KERNEL_HEAP_SIZE
// Initial kernel heap capacity in MiB.
#define CONFIG_KERNEL_HEAP_SIZE 256
#endif

#ifndef CONFIG_USER_MMAP_START
// Base address used for user mmap allocations.
#define CONFIG_USER_MMAP_START 0x0000400000000000UL
#endif

#ifndef CONFIG_USER_BRK_START
// Initial user brk address for process data/heap growth.
#define CONFIG_USER_BRK_START 0x0000700000000000UL
#endif

#ifndef CONFIG_USER_BRK_END
// Upper bound of the user brk region.
#define CONFIG_USER_BRK_END 0x00007ffff0000000UL
#endif

#ifndef CONFIG_USER_ELF_HEADER_START
// User virtual address where the ELF image/header mapping begins.
#define CONFIG_USER_ELF_HEADER_START 0x0000300000000000UL
#endif

#ifndef CONFIG_KERNEL_DEFAULT_USER_APP
// User application launched automatically when auto-start is enabled.
#define CONFIG_KERNEL_DEFAULT_USER_APP "/apps/builtin/browser/browser.elf"
#endif

#ifndef CONFIG_KERNEL_BOOT_LOGO
#define CONFIG_KERNEL_BOOT_LOGO 1
#endif

#ifndef CONFIG_KERNEL_START_DESKTOP
#define CONFIG_KERNEL_START_DESKTOP 1
#endif

#ifndef CONFIG_KERNEL_START_COMPONENT_FLUSHER
#define CONFIG_KERNEL_START_COMPONENT_FLUSHER 1
#endif

#ifndef CONFIG_KERNEL_AUTO_START_USER_APP
#define CONFIG_KERNEL_AUTO_START_USER_APP 1
#endif

#ifndef CONFIG_KERNEL_LOAD_MODULES
#define CONFIG_KERNEL_LOAD_MODULES 1
#endif

#ifndef CONFIG_KERNEL_ENABLE_PROCESS_KILLER
#define CONFIG_KERNEL_ENABLE_PROCESS_KILLER 0
#endif

#ifndef CONFIG_KERNEL_AHCI_QEMU_ACCEL
#define CONFIG_KERNEL_AHCI_QEMU_ACCEL 1
#endif

#ifndef CONFIG_KERNEL_BUSYBOX_ALIASES
#define CONFIG_KERNEL_BUSYBOX_ALIASES 1
#endif

/* High-volume diagnostics are opt-in: synchronous serial output can distort timing. */
#ifndef CONFIG_KERNEL_DEBUG_SCHEDULER_FMANAGER_TIMER_LOG
// Sample scheduler state when fmanager is runnable (default: off).
#define CONFIG_KERNEL_DEBUG_SCHEDULER_FMANAGER_TIMER_LOG 0
#endif

#ifndef CONFIG_KERNEL_DEBUG_GRAPHICS_SYSCALL_TIMING
// Log slow graphics syscall durations (default: off).
#define CONFIG_KERNEL_DEBUG_GRAPHICS_SYSCALL_TIMING 0
#endif

#ifndef CONFIG_KERNEL_DEBUG_MOUSE_LOOP
// Log sampled mouse-loop state (default: off).
#define CONFIG_KERNEL_DEBUG_MOUSE_LOOP 0
#endif

#ifndef CONFIG_KERNEL_DESKTOP_DEBUG_INPUT_ECHO
#define CONFIG_KERNEL_DESKTOP_DEBUG_INPUT_ECHO 1
#endif

#ifndef CONFIG_OS_EDITION
// Edition label exposed by the boot screen and system version interfaces.
#if defined(CONFIG_BUILD_EDITION_RELEASE)
#define CONFIG_OS_EDITION "ReleaseVersion"
#else
#define CONFIG_OS_EDITION "BetaVersion"
#endif
#endif

#ifndef CONFIG_KN_VERSION
// Kernel release string reported by the bootloader/kernel.
#define CONFIG_KN_VERSION "XSK 2.1.0"
#endif

// Inherit CONFIG_OS_VERSION and the derived macros after applying the product defaults.
// A standalone OpenXJ380 build may have generated its own build_config.h.
#pragma push_macro("CONFIG_KERNEL_BUSYBOX_ALIASES")
#pragma push_macro("CONFIG_KERNEL_BUILTIN_XHCI")
#undef CONFIG_KERNEL_BUSYBOX_ALIASES
#undef CONFIG_KERNEL_BUILTIN_XHCI
#include "../OpenXJ380/kernel/build_settings.h"
#pragma pop_macro("CONFIG_KERNEL_BUILTIN_XHCI")
#pragma pop_macro("CONFIG_KERNEL_BUSYBOX_ALIASES")

#endif
