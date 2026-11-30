# XJ380 product modules

This directory owns product modules: `graphics/` builds `out/graphics.sys` for
XJ380's graphics and windowing layer. Modules are loaded at kernel privilege;
they are not user-space applications.

Common modules live in [`OpenXJ380/kmod`](../OpenXJ380/kmod/README.md):
`e1000`, `rtl8139`, `virtio-net`, `netserver`, and `xhci`. Their sources, compiler
rules, link order, and image artifact list are owned by
`OpenXJ380/tools/kernel_modules.py`. The parent generator consumes that graph
and appends graphics; it does not keep copies of common drivers or lwIP.

From the XJ380 repository root:

```sh
python3 tools/gen_ninja.py --out build.ninja
./ninja -f build.ninja kmods
```

Artifacts keep their `out/*.sys` names and are installed into `/system/mod`.
`BUILTIN_XHCI=1` (default) links the shared xHCI sources into the kernel and omits
`xhci.sys` from the image. Use `BUILTIN_XHCI=0` consistently for graph generation,
building, and image staging to load xHCI as a module. Both configurations build
an xHCI module artifact from separate PIC objects.

Keep mandatory kernel code in the provider's `kernel/`, built-in hardware
drivers in its `driver/`, and common loadable drivers in its `kmod/`.
The existing sound drivers remain built in; this migration does not split them.
