#pragma once

#include "display_default.h"
#include "../../driver/ps2/vmmouse.h"

namespace gpu {
inline DisplayBounds parse_vmware_viewport(const char *reply, uint32_t size)
{
    // Successful GuestRPC replies start with "1 ". Accept exactly two
    // positive decimal dimensions and at most one trailing NUL.
    if (size < 5 || reply[0] != '1' || reply[1] != ' ') return {};
    if (!reply[size - 1]) --size;
    uint32_t offset = 2;
    const auto dimension = [&]() {
        uint32_t value = 0;
        while (offset < size && reply[offset] >= '0' && reply[offset] <= '9')
        {
            value = value * 10 + (reply[offset++] - '0');
            if (value > 16384) return 0U;
        }
        return value;
    };
    const uint32_t width = dimension();
    if (offset >= size || reply[offset++] != 'x') return {};
    const DisplayBounds bounds{width, dimension()};
    return offset == size && bounds.valid() ? bounds : DisplayBounds{};
}

// Workstation does not always implement GETSCREENSIZE. The host can
// supply the drawable console area independently of SVGA's maximum mode.
// Use one short, read-only RPCI request over the low-bandwidth message port.
inline DisplayBounds vmware_guest_viewport()
{
    constexpr uint32_t open = 0, send_size = 1, send_word = 2, receive_size = 3, receive_word = 4, ack = 5, close = 6;
    constexpr uint32_t success = 1U << 16, available = 2U << 16;
    uint32_t channel = 0, cookie_high = 0, cookie_low = 0, data = 0, status = 0, response = 0;
    const auto message = [&](uint32_t op, uint32_t word) {
        uint32_t magic = 0x564d5868, high = cookie_high, low = cookie_low;
        data = word;
        status = (op << 16) | 30U;
        response = channel | 0x5658;
        __asm__ volatile("inl %%dx, %%eax"
                         : "+a"(magic), "+b"(data), "+c"(status), "+d"(response), "+S"(high), "+D"(low)
                         :
                         : "memory", "cc");
        if (!(status & success)) return false;
        if (op == open)
        {
            channel = response & 0xffff0000U;
            cookie_high = high;
            cookie_low = low;
        }
        return true;
    };
    if (!message(open, 0x49435052U | 0x80000000U)) return {};
    const auto read = [&]() -> DisplayBounds {
        constexpr char request[] = "info-get guestinfo.xj380.viewport";
        constexpr uint32_t length = sizeof(request) - 1;
        if (!message(send_size, length)) return {};
        for (uint32_t i = 0; i < length; i += 4)
        {
            uint32_t word = 0;
            for (uint32_t j = 0; j < 4 && i + j < length; ++j)
                word |= uint32_t(request[i + j]) << (8 * j);
            if (!message(send_word, word)) return {};
        }
        if (!message(receive_size, 0) || !(status & available) || (response >> 16) != send_size) return {};
        char reply[32];
        const uint32_t size = data;
        if (size > sizeof(reply)) return {};
        for (uint32_t i = 0; i < size; i += 4)
        {
            if (!message(receive_word, 1) || (response >> 16) != send_word) return {};
            for (uint32_t j = 0; j < 4; ++j) reply[i + j] = char(data >> (8 * j));
        }
        if (!message(ack, 1)) return {};
        return parse_vmware_viewport(reply, size);
    };
    const DisplayBounds bounds = read();
    message(close, 0);
    return bounds;
}
} // namespace gpu
