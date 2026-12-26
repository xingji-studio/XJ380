#pragma once

#include <drm/xj380_drm.h>

// Linux DRM ioctl layouts consumed by the fixed-mode XJ380 card. Keep these
// separate from the private scanout state and the existing VirGL render ABI.
namespace xj380_drm::abi {
struct Version
{
    int32_t  major, minor, patch, pad;
    uint64_t name_bytes, name, date_bytes, date, description_bytes, description;
};
struct Capability
{ uint64_t id, value; };
struct Resources
{
    uint64_t fb_ids, crtc_ids, connector_ids, encoder_ids;
    uint32_t fbs, crtcs, connectors, encoders, min_width, max_width, min_height, max_height;
};
struct Crtc
{
    uint64_t connectors;
    uint32_t connector_count, id, framebuffer, x, y, gamma_size, mode_valid;
    Mode     mode;
};
struct Encoder
{ uint32_t id, type, crtc, possible_crtcs, possible_clones; };
struct Connector
{
    uint64_t encoder_ids, modes, properties, values;
    uint32_t mode_count, property_count, encoder_count, encoder, id, type, type_id;
    uint32_t connection, mm_width, mm_height, subpixel, pad;
};
struct DumbCreate
{
    uint32_t height, width, bpp, flags, handle, pitch;
    uint64_t size;
};
struct DumbMap
{
    uint32_t handle, pad;
    uint64_t offset;
};
struct GemClose
{ uint32_t handle, pad; };
struct PrimeHandle
{
    uint32_t handle, flags;
    int32_t  fd;
};
struct DmaBufSync
{ uint64_t flags; };
struct AddFb
{ uint32_t id, width, height, pitch, bpp, depth, handle; };
struct AddFb2
{
    uint32_t id, width, height, format, flags;
    uint32_t handles[4], pitches[4], offsets[4];
    uint64_t modifiers[4];
};
struct Flip
{
    uint32_t crtc, framebuffer, flags, reserved;
    uint64_t cookie;
};
struct Cursor2
{
    uint32_t flags, crtc;
    int32_t  x, y;
    uint32_t width, height, handle;
    int32_t  hot_x, hot_y;
};
struct PlaneResources
{
    uint64_t ids;
    uint32_t count, pad;
};
struct Plane
{
    uint32_t id, crtc, framebuffer, possible_crtcs, gamma_size, formats;
    uint64_t format_ids;
};
struct Properties
{
    uint64_t ids, values;
    uint32_t count, object, type, pad;
};
struct PropertyEnum
{
    uint64_t value;
    char     name[32];
};
struct Property
{
    uint64_t values, enums;
    uint32_t id, flags;
    char     name[32];
    uint32_t value_count, enum_count;
};
struct SetConnectorProperty
{
    uint64_t value;
    uint32_t property, connector;
};
struct SetObjectProperty
{
    uint64_t value;
    uint32_t property, object, type, pad;
};
static_assert(sizeof(Version) == 64 && sizeof(Resources) == 64 && sizeof(Crtc) == 104 && sizeof(Encoder) == 20 &&
                  sizeof(Connector) == 80 && sizeof(DumbCreate) == 32 && sizeof(DumbMap) == 16 &&
                  sizeof(PrimeHandle) == 12 && sizeof(DmaBufSync) == 8 && sizeof(AddFb2) == 104 && sizeof(Flip) == 24 &&
                  sizeof(PlaneResources) == 16 && sizeof(Plane) == 32 && sizeof(Properties) == 32 &&
                  sizeof(PropertyEnum) == 40 && sizeof(Property) == 64 && sizeof(SetConnectorProperty) == 16 &&
                  sizeof(SetObjectProperty) == 24 && sizeof(Cursor2) == 36,
              "Linux x86-64 DRM ioctl ABI");

constexpr uint32_t command(uint32_t number, uint32_t bytes = 0, uint32_t direction = 3)
{ return ((bytes ? direction : 0) << 30) | (bytes << 16) | ('d' << 8) | number; }
constexpr uint32_t version = command(0, sizeof(Version)), cap = command(0x0c, sizeof(Capability));
constexpr uint64_t cap_prime          = 5;
constexpr uint64_t prime_import       = 1;
constexpr uint64_t prime_export       = 2;
constexpr uint32_t client_cap         = command(0x0d, sizeof(Capability), 1);
constexpr uint32_t auth_magic         = command(0x11, sizeof(uint32_t), 1);
constexpr uint32_t prime_handle_to_fd = command(0x2d, sizeof(PrimeHandle));
constexpr uint32_t prime_fd_to_handle = command(0x2e, sizeof(PrimeHandle));
constexpr uint32_t dma_buf_sync       = (1U << 30) | (sizeof(DmaBufSync) << 16) | ('b' << 8);
constexpr uint32_t set_master = command(0x1e), drop_master = command(0x1f);
constexpr uint32_t resources = command(0xa0, sizeof(Resources)), get_crtc = command(0xa1, sizeof(Crtc));
constexpr uint32_t set_crtc = command(0xa2, sizeof(Crtc)), get_encoder = command(0xa6, sizeof(Encoder));
constexpr uint32_t get_connector = command(0xa7, sizeof(Connector));
constexpr uint32_t get_property = command(0xaa, sizeof(Property));
constexpr uint32_t set_connector_property = command(0xab, sizeof(SetConnectorProperty));
constexpr uint32_t create_dumb = command(0xb2, sizeof(DumbCreate)), map_dumb = command(0xb3, sizeof(DumbMap));
constexpr uint32_t destroy_dumb = command(0xb4, sizeof(uint32_t)), close_gem = command(9, sizeof(GemClose), 1);
constexpr uint32_t add_fb = command(0xae, sizeof(AddFb)), add_fb2 = command(0xb8, sizeof(AddFb2));
constexpr uint32_t remove_fb = command(0xaf, sizeof(uint32_t)), page_flip = command(0xb0, sizeof(Flip));
constexpr uint32_t get_planes = command(0xb5, sizeof(PlaneResources)), get_plane = command(0xb6, sizeof(Plane));
constexpr uint32_t get_properties = command(0xb9, sizeof(Properties));
constexpr uint32_t set_object_property = command(0xba, sizeof(SetObjectProperty));
constexpr uint32_t cursor2 = command(0xbb, sizeof(Cursor2));
constexpr uint32_t cursor_bo = 1U, cursor_move = 2U;
constexpr uint32_t object_connector = 0xc0c0c0c0, object_crtc = 0xcccccccc, object_plane = 0xeeeeeeee;
constexpr uint32_t property_enum = 1U << 3;
} // namespace xj380_drm::abi
