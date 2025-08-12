#pragma once

#include "stdint.h"
#include "krlibc.h"

typedef struct user_control_block ucb_t;

typedef enum {
    Ordinary, // 普通
    Super,    // 提升
    Kernel    // 内核态
} UserLevel;

struct user_control_block {
    char      name[50];         // 用户名
    int       uid;              // 用户ID
    UserLevel permission_level; // 权限等级
};