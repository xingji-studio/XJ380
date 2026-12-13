# Wayland server compatibility regression

The KDE startup log reported `wl_subcompositor isn't supported by the host
compositor`. The production registry lacked that global; xdg-shell also rejected
`create_positioner` and `get_popup` as invalid requests. The server now handles
those requests with actual cached surface-tree state, composition and input,
not registry-only stubs. The implementation is independently written against
the published protocols; no compositor implementation was imported.

Run the deterministic host regressions from the repository root:

```sh
python3 -B -m unittest discover -s tests -p 'test_wayland*.py' -v
./ninja all -j4
```

The tests compile the production server through the guarded project Ninja and
use ASan/UBSan with leak checking. Coverage includes parent/child commit order,
inherited synchronization and desync release, pending versus cached state,
position/stack double buffering, premultiplied alpha/scaling, negative extents,
resource limits, role permanence, orphan/ID reuse, captured-child destruction,
callbacks, released/destroyed SHM and GPU buffers, child-local input/regions,
implicit pointer grabs, popup configure/ack/placement, grab focus and dismissal.
Both host and prepared XBPS `wayland-info` must enumerate `wl_subcompositor`.

Guest acceptance is separate. Rebuild an independent full KDE image without
copying the host Clang runtime:

```sh
IMAGE_DESKTOP=kde IMAGE_TOOLCHAIN=none VDISK_IMAGE=XJ380-kde-server.img ./ninja vdisk
```

The user starts QEMU directly. Before Plasma, the existing launcher runs
`wayland-info` and records its exit status and registry in the application log.
Check for `wl_subcompositor`, then inspect the first new KWin or protocol error.
`xdg_positioner` and `xdg_popup` are child interfaces, not independent registry
globals, so their absence from that listing is normal. Do not use a host display
or an unchanged old image as proof of the guest's new protocol support.

Limitations: the native adapter still clips a composed canvas to its actual
window size; external popup geometry/overlays and automatic native canvas growth
are not complete. Client cursor imagery, cross-application clipboard, IME and
full desktop acceptance remain pending. The separately observed D-Bus
`Error sending credentials ... Invalid argument` is not fixed by these Wayland
changes. Syscall 222 is also not implemented generally; the user's verified
`timeout` alarm fallback is independent of this server correction.

## Verification on December 13, 2026

- All 25 surface-tree scenarios, both real `wayland-info` clients, the nine KDE
  launcher diagnostic tests and `./ninja all -j4` passed.
- `XJ380-kde-server.img` was built with the command above in an isolated staging
  directory. The image builder's filesystem/GPT checks passed. Readback confirmed
  `/config/desktop/session=kde`, the pre-launch probe, and exact binary matches:
  `wayland.elf` SHA-256
  `4d5d2020b88aece7b98a38920224aa774ad33c12816c9713dc6aa91283c9ed9c`;
  `x11.elf` SHA-256
  `9d8133b3bde9efdea738cc3ba5612ade6112d0bf1ae724665a48bd0d85a7067c`.
- The broader build-graph suite passed 31 of 32 tests. Its existing
  `test_graphics_worker_dispatches_keyboard_characters_to_user_windows` assertion
  requires literal `graphics_input_pop(&event)`, but unchanged HEAD already uses
  `graphics_input_pop(event)` in `kmod/graphics/graphics.cpp`. Neither that source
  nor that assertion was changed as part of this fix.
- No QEMU run was performed by the agent. The existing user modification to
  `special/main.cpp` was preserved and excluded from the commits; the integration
  build/image uses the working tree, including that local modification.
