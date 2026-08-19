#pragma once

// Fields accessed directly by kernel/intr/handler.S.
#define PROCESSOR_CURRENT_TASK_OFFSET     0x4c0
#define PROCESSOR_SYSCALL_USER_RSP_OFFSET 0x4e8
#define PROCESSOR_SYSCALL_USER_RAX_OFFSET 0x4f0
#define THREAD_SYSCALL_STACK_OFFSET       0xb68
#define THREAD_SYSCALL_USER_RSP_OFFSET    0xb70
