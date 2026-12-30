#pragma once

#include <string.h>
#include <syscall/sxah_online_account.h>

constexpr unsigned XINGJI_AVATAR_SIZE  = SXAH_AVATAR_SIZE;
constexpr size_t   XINGJI_AVATAR_LIMIT = 2304 * 1024; // 512x512 RGBA16 plus PNG overhead.

using XingjiAvatar = SxahAvatarPixels;

bool xingji_decode_avatar(const uint8_t *png, size_t bytes, XingjiAvatar &out);
