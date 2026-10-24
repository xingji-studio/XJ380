# Screen capture and reserved security ABI

The system screenshot tool is `/apps/system/snippingtool.elf`. Start it with
Win+Shift+S, drag a rectangle to save it, press Enter to save the full screen, or
press Esc to cancel. Passing `--fullscreen` saves the full screen immediately,
without creating the selection overlay. Images are 24-bit BMP files under
`/users/<username>/desktop/screenshot-YYYYMMDD-HHMMSS.bmp`; existing names receive
a numeric suffix. The tool reports the save result using the existing notification
service. That notification is separate from the reserved capture-access reminder.
Saving uses exclusive POSIX file descriptors and handles interrupted/short writes;
the legacy XAPI-backed `fwrite` replaces the file on each call and cannot stream
a BMP header followed by rows. Failed saves remove the incomplete new file.

## Public ABI

| Function | Syscall macro | Number | Status |
| --- | --- | --- | --- |
| `xapi_CaptureScreen(buffer, pixel_capacity, width, height)` | `XAPI_CAPTURE_SCREEN` | 7473 | Available |
| `xapi_SetSecret()` | `XAPI_SET_SECRET` | 7486 | Reserved; returns `-ENOSYS` |

7485 belongs to `XAPI_IME_USER_DATA`. It was allocated after the initial screenshot
plan, so the secret API uses 7486 to preserve the input method ABI. It returns
a signed `INT64` status.

`xapi_CaptureScreen(NULL, 0, &width, &height)` queries dimensions without reading
pixels. Otherwise the caller supplies at least `width * height` pixels. Output
is tightly packed RGBA, row-major from the top left, with alpha fixed to 255.
The existing `UINT64` return type encodes zero for success or a negative errno;
cast to `INT64` before inspecting failures. Width and height pointers are required
and receive the current dimensions, including when capacity is insufficient.

- `-ENODEV`: no composed screen is available.
- `-EINVAL`: invalid dimensions or size arithmetic.
- `-EFAULT`: an output pointer is not writable in the calling process.
- `-ENOSPC`: capacity is insufficient; query/resize and retry.
- `-ENOMEM`: no kernel snapshot buffer could be allocated.
- `-EAGAIN`: composition is in progress; retry after yielding.

The kernel copies a stable composed frame using the compositor's nonblocking
publication gate. Allocation and copying to user memory happen outside that
gate, and no sheet metadata spin lock is held across the full-screen copy.
The image contains compositor layers; framebuffer-only overlays and applications
that draw directly through fbdev are outside this composed-screen API.

## Reserved only: capture-access reminder

The pixel-read path in `do_xapi_CaptureScreen` reserves an authorization/reminder
point and a data-delivery point. No new public syscall is needed. When the
notification infrastructure is ready, the kernel must identify the caller and
emit a trusted reminder for actual pixel reads, including calls from applications
other than the screenshot tool. Dimension-only queries should not emit duplicate
reminders. The caller must not be able to suppress the reminder. Do not send
notifications while holding sheet/dock spin locks or disabling scheduling.

No capture-access reminder is emitted in this version.

## Reserved only: process-lifetime protection

SetSecret currently returns `-ENOSYS` without changing any state. Applications
must check that result; linking or calling this placeholder does not protect
their content. There is deliberately no successful no-op implementation.

The future contract is:

- The caller marks its entire process. Calls are idempotent and there is no
  public API to clear the mark while the process is alive.
- While any marked process is alive, all new screen-pixel reads fail with
  `-EACCES`, including reads by that process itself. Background, minimized,
  windowless, or blocked processes remain protected.
- Threads share the process mark. Process creation/fork/exec and process teardown
  need explicit integration; the intended safe defaults are inheritance on fork
  and preservation across exec. One thread exiting must not clear protection.
- Normal exit, crashes, forced termination, and creation failure must release
  ownership exactly once. Capture resumes only after the last marked process
  and its active kernel operations are gone. Keep this state separate from the
  scheduler's global boot gate and per-CPU preemption depth.
- A successful SetSecret return must synchronize with in-flight captures and
  their delivery to user memory. A check followed by an unsynchronized copy is
  insufficient. Pixels delivered before protection took effect cannot be revoked.
- Apply the same policy to fbdev reads and mappings, including previously created
  mappings, and any other pixel-read path before claiming system-wide protection.

Process state, notification behavior, access denial, and fbdev mapping revocation
are not implemented here. Their integration points and contract are reserved for
the later security implementation.

## Validation

Host regression commands:

```sh
python3 -B -m unittest discover -s tests -p test_screen_capture.py -v
python3 -B -m unittest discover -s tests -p test_gen_ninja.py -v
python3 -B -m unittest discover -s tests -p test_keyboard_shortcuts.py -v
python3 tools/gen_ninja.py --out build.ninja
ninja -f build.ninja all -j8
```

The screenshot tests run production C++ code on the host with simulated syscall
and GUI boundaries. They cover the reserved syscall in both kernel dispatchers,
the lowercase public API, compositor contention, user-copy errors, capacity/overflow
checks, bounded retries, BMP row order/padding, interrupted/short writes, exclusive
creation, and cleanup after a partially written file.

On 2026-10-23, QEMU with four CPUs also exercised the actual syscall boundary:
`xapi_SetSecret()` returned `-38` (`-ENOSYS`), capture returned a complete
1280x768 RGBA image, and insufficient capacity was rejected. Win+Shift+S, Enter,
mouse selection, `--fullscreen`, and Esc were exercised. Extracting the saved
files from the test disk confirmed two 1280x768 BMPs of 2,949,174 bytes and a
201x141 BMP of 85,218 bytes, including its expected RGB pixel values. All four
screenshot processes exited with code zero, and cancellation created no file.

These tests used a private copy of the existing disk image. Normal GUI login was
blocked by the worktree's input-method filesystem access checks rejecting user
profile initialization, so screenshot runtime checks used a temporary application
as the test image's startup entry. This does not establish a normal GUI-login
regression pass; the original image and its accounts were not modified.
