#pragma once

// Product-owned ABI; keep identical to user/xapi/include/xpaint.h.
#define XAPI_WINDOW_PAINT 7494
#define XPAINT_BEGIN      0U
#define XPAINT_COMMIT     1U
#define XPAINT_CANCEL     2U

// Surface handles are IDs, never pointers into the kernel address space.
#define XPAINT_HANDLE_MASK 0xffff000000000000ULL
#define XPAINT_HANDLE_TAG  0x7ffe000000000000ULL
