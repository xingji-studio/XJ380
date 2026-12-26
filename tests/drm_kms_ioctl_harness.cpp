#include "../driver/drm/kms_device.cpp"
#include "../driver/drm/xj380_drm.cpp"

extern "C" int puts(const char *);
extern "C" int vsnprintf(char *, size_t, const char *, __builtin_va_list);

int snprintf(char *out, size_t size, const char *fmt, ...)
{
    __builtin_va_list args;
    __builtin_va_start(args, fmt);
    const int result = vsnprintf(out, size, fmt, args);
    __builtin_va_end(args);
    return result;
}

#define CHECK(condition) do { if (!(condition)) { puts(#condition); return 1; } } while (0)

// Run the production ioctl dispatcher, including uaccess, with a simulated
// user stack and an in-memory scanout instead of the kernel and firmware.
static page_directory_t pages{};
static process_control_block process{};
static thread_control_block task{};
static bool vm_locked, device_locked;
static uint64_t readonly_page;
static unsigned acquires, releases, presents;
static int present_error;
static uint32_t pixel = 0x12345678, screen;

bool no_interrupt = true;
bool scheduler_is_enabled() { return false; }
void enable_intr() { __builtin_trap(); }
void disable_intr() { __builtin_trap(); }
tcb_t get_current_task() { return &task; }
tcb_t kernel_operation_enter() { return &task; }
void kernel_operation_leave(tcb_t) {}
void mm_op_lock_acquire() { if (device_locked || vm_locked) __builtin_trap(); vm_locked = true; }
void mm_op_lock_release() { if (device_locked || !vm_locked) __builtin_trap(); vm_locked = false; }
int mutex_lock_recoverable(mutex_t *, bool *) { if (device_locked) __builtin_trap(); device_locked = true; return 0; }
int mutex_unlock(mutex_t *) { if (!device_locked) __builtin_trap(); device_locked = false; return 0; }
uint64_t translate_address(page_directory_t *, uint64_t address) { return address < PAGE_SIZE ? 0 : address; }
bool page_table_get_flags(page_directory_t *, uint64_t address, uint64_t *flags)
{
    *flags = PTE_PRESENT | PTE_USER | (address == readonly_page ? 0 : PTE_WRITEABLE);
    return true;
}
errno_t lazy_tryalloc(pcb_t, uint64_t) { return -EFAULT; }
void *phys_to_virt(uint64_t address) { return reinterpret_cast<void *>(address); }
bool try_write_serial_fmt(const char *, ...) { return true; }
bool permissions_modal_active() { return false; }
void poll_notify_readiness() {}
uint64_t shared_frame_allocate() { __builtin_trap(); }
void shared_frame_release(uint64_t) { __builtin_trap(); }
vfs_node_t vfs_node_alloc(vfs_node_t, const char *) { __builtin_trap(); }
errno_t vfs_close(vfs_node_t) { __builtin_trap(); }
UserInfo *task_effective_user() { __builtin_trap(); }
uint32_t user_uid(const UserInfo *) { __builtin_trap(); }
uint32_t user_gid(const UserInfo *) { __builtin_trap(); }
FdOperationRecord *fd_operation_acquire(int, int &) { __builtin_trap(); }
void fd_operation_release(FdOperationRecord *) { __builtin_trap(); }
fd_file_handle *fd_operation_handle(FdOperationRecord *) { __builtin_trap(); }
int fd_install_handle(pcb_t, fd_file_handle *, int, bool, FdOperationRecord **) { __builtin_trap(); }
int fd_retire_handle(fd_file_handle *) { __builtin_trap(); }
fd_file_handle *fd_detach_descriptor_if(pcb_t, size_t, fd_file_handle *) { __builtin_trap(); }

extern "C" int main()
{
    process.pagedir = &pages;
    task.parent_group = &process;
    authorized = [] { return true; };
    kms_fsid = 1;
    File first{}, second{};
    vfs_node first_node{}, second_node{};
    first_node.fsid = second_node.fsid = kms_fsid;
    first_node.handle = &first;
    second_node.handle = &second;
    CHECK(card.initialize(1, 1,
                          {nullptr, [](void *) { ++acquires; return 0; }, [](void *) { ++releases; },
                           [](void *, const Framebuffer &frame, uint64_t &ns) {
                               if (present_error) return present_error;
                               FrameBufferConfig config{reinterpret_cast<uint8_t *>(&screen), 1, 1, 1, kBGRR};
                               const int result = present_gop(config, sizeof(screen), frame);
                               if (!result) ++presents;
                               ns = presents * 1000000;
                               return result;
                           }}));
    CHECK(card.claim_primary(first.flips));
    uint64_t frame_page = uint64_t(&pixel);
    Backing backing{&frame_page, sizeof(pixel), 1};
    first.buffers[0] = {&backing, 1, 2};
    first.framebuffers[0] = {{1, 1, 4, 0, xrgb8888}, &first.buffers[0], 1};
    uint32_t connector = connector_id;
    uapi::Crtc mode{};
    mode.connectors = uint64_t(&connector);
    mode.connector_count = 1;
    mode.id = crtc_id;
    mode.framebuffer = 1;
    mode.mode_valid = 1;
    mode.mode = card.mode();
    CHECK(xj380_kms_ioctl(&first_node, uapi::set_crtc, &mode) == 0 && screen == pixel);

    // KWin's legacy configuration sends CURSOR2 (BO | MOVE) with a zero
    // handle to hide the hardware cursor, even with a software cursor.
    constexpr uint32_t cursor_request = 0xc02464bb;
    static_assert(abi::cursor2 == cursor_request, "Linux CURSOR2 ioctl number");
    abi::Cursor2 hide{3, crtc_id, -12, 16, 64, 64, 0, 2, 3};
    const int cursor_result = xj380_kms_ioctl(&first_node, cursor_request, &hide);
    if (cursor_result == -ENOTTY) puts("CURSOR2 returned -ENOTTY after successful SETCRTC");
    CHECK(cursor_result == 0);
    CHECK(xj380_kms_ioctl(&second_node, cursor_request, &hide) == -EACCES);
    CHECK(xj380_kms_ioctl(&first_node, cursor_request, nullptr) == -EFAULT);
    hide.crtc = connector_id;
    CHECK(xj380_kms_ioctl(&first_node, cursor_request, &hide) == -ENOENT);
    hide.crtc = crtc_id;
    hide.flags = 0;
    CHECK(xj380_kms_ioctl(&first_node, cursor_request, &hide) == -EINVAL);
    hide.flags = 7;
    CHECK(xj380_kms_ioctl(&first_node, cursor_request, &hide) == -EINVAL);
    hide.flags = 2;
    CHECK(xj380_kms_ioctl(&first_node, cursor_request, &hide) == -EOPNOTSUPP);
    hide.flags = 1;
    hide.handle = first.buffers[0].handle;
    CHECK(xj380_kms_ioctl(&first_node, cursor_request, &hide) == -EOPNOTSUPP);
    hide.handle = 0;
    CHECK(xj380_kms_ioctl(&first_node, cursor_request, &hide) == 0);
    CHECK(screen == pixel && presents == 1 && !releases &&
          card.current_framebuffer() == 1 && !first.flips.readable());

    abi::Connector output{};
    output.id = connector_id;
    CHECK(xj380_kms_ioctl(&first_node, abi::get_connector, &output) == 0 && output.property_count == 1);
    uint32_t property_id = 0;
    uint64_t value = -1;
    output.mode_count = output.encoder_count = 0;
    output.properties = uint64_t(&property_id);
    output.values = uint64_t(&value);
    CHECK(xj380_kms_ioctl(&first_node, abi::get_connector, &output) == 0 && property_id && value == 0);
    abi::Properties properties{0, 0, 0, connector_id, abi::object_connector, 0};
    CHECK(xj380_kms_ioctl(&second_node, abi::get_properties, &properties) == 0 && properties.count == 1);
    properties.ids = uint64_t(&property_id);
    properties.values = uint64_t(&value);

    static_assert(abi::get_property == 0xc04064aa && abi::set_connector_property == 0xc01064ab &&
                  abi::set_object_property == 0xc01864ba, "Linux DRM property ioctl numbers");
    abi::Property property{};
    property.id = property_id;
    CHECK(xj380_kms_ioctl(&first_node, abi::get_property, &property) == 0 && property.flags == abi::property_enum);
    CHECK(!strcmp(property.name, "DPMS") && property.value_count == 4 && property.enum_count == 4);
    alignas(PAGE_SIZE) static abi::PropertyEnum enums[4];
    uint64_t values[4]{};
    property.values = uint64_t(values);
    property.enums = uint64_t(enums);
    readonly_page = uint64_t(enums);
    CHECK(xj380_kms_ioctl(&first_node, abi::get_property, &property) == -EFAULT);
    readonly_page = 0;
    CHECK(xj380_kms_ioctl(&first_node, abi::get_property, &property) == 0);
    CHECK(values[0] == 0 && values[1] == 1 && values[2] == 2 && values[3] == 3);
    CHECK(enums[0].value == 0 && !strcmp(enums[0].name, "On") &&
          enums[3].value == 3 && !strcmp(enums[3].name, "Off"));

    // Replay the legacy request and value observed after KWin's first scanout.
    abi::SetObjectProperty off{3, property_id, connector_id, abi::object_connector, 0};
    abi::SetObjectProperty bad_value{4, property_id, connector_id, abi::object_connector, 0};
    abi::SetObjectProperty bad_property{0, 0, connector_id, abi::object_connector, 0};
    abi::SetObjectProperty bad_object{3, property_id, crtc_id, abi::object_crtc, 0};
    CHECK(xj380_kms_ioctl(&second_node, abi::set_object_property, &off) == -EACCES);
    CHECK(xj380_kms_ioctl(&first_node, abi::set_object_property, nullptr) == -EFAULT);
    CHECK(xj380_kms_ioctl(&first_node, abi::set_object_property, &bad_value) == -EINVAL);
    CHECK(xj380_kms_ioctl(&first_node, abi::set_object_property, &bad_property) == -EINVAL);
    CHECK(xj380_kms_ioctl(&first_node, abi::set_object_property, &bad_object) == -ENOENT);
    present_error = -EIO;
    CHECK(xj380_kms_ioctl(&first_node, abi::set_object_property, &off) == -EIO && screen == pixel);
    CHECK(xj380_kms_ioctl(&first_node, abi::get_properties, &properties) == 0 && value == 0);
    present_error = 0;
    CHECK(xj380_kms_ioctl(&first_node, 0xc01864ba, &off) == 0);
    CHECK(screen == 0 && acquires == 1 && releases == 0 && presents == 2);
    CHECK(xj380_kms_ioctl(&second_node, abi::get_properties, &properties) == 0 && value == 3);
    CHECK(xj380_kms_ioctl(&first_node, abi::set_object_property, &off) == 0 && presents == 2);
    abi::Flip flip{crtc_id, 1, 1, 0, 5};
    CHECK(xj380_kms_ioctl(&first_node, abi::page_flip, &flip) == -EINVAL && !first.flips.readable());

    abi::SetConnectorProperty on{0, property_id, connector_id};
    present_error = -EIO;
    CHECK(xj380_kms_ioctl(&first_node, abi::set_connector_property, &on) == -EIO && screen == 0);
    CHECK(xj380_kms_ioctl(&first_node, abi::get_properties, &properties) == 0 && value == 3);
    present_error = 0;
    CHECK(xj380_kms_ioctl(&first_node, abi::set_connector_property, &on) == 0 && screen == pixel);
    CHECK(xj380_kms_ioctl(&first_node, abi::get_properties, &properties) == 0 && value == 0);
    CHECK(xj380_kms_ioctl(&first_node, abi::page_flip, &flip) == 0 && first.flips.readable());

    CHECK(xj380_kms_ioctl(&first_node, abi::set_object_property, &off) == 0);
    CHECK(xj380_kms_ioctl(&first_node, abi::set_crtc, &mode) == 0 && screen == pixel);
    CHECK(xj380_kms_ioctl(&first_node, abi::get_properties, &properties) == 0 && value == 0);
    CHECK(xj380_kms_ioctl(&first_node, abi::set_object_property, &off) == 0 && screen == 0);
    card.close(first.flips);
    CHECK(releases == 1 && !first.flips.readable());
    CHECK(xj380_kms_ioctl(&second_node, abi::get_properties, &properties) == 0 && value == 0);
    CHECK(card.claim_primary(second.flips));
    CHECK(xj380_kms_ioctl(&second_node, abi::set_object_property, &off) == 0 && acquires == 1);
    CHECK(xj380_kms_ioctl(&second_node, abi::set_connector_property, &on) == 0 && acquires == 1);
    return 0;
}
