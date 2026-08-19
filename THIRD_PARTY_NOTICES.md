# Third-Party Notices

This repository contains third-party source code and headers that remain under
their respective upstream licenses. Binary distributions should reproduce the
required notices for components that require attribution in documentation or
other shipped materials.

## Included third-party components

- `driver/fs/fatfs`
  - Upstream: FatFs by ChaN
  - License style: permissive source/binary redistribution notice in file
    headers

- `graphics/image/stbi.h`
  - Upstream: `stb_image`
  - License style: MIT or public domain, as embedded in the file

- `graphics/image/stbir.h`
  - Upstream: `stb_image_resize`
  - License style: MIT or public domain, as embedded in the file

- `include/elf.h`
  - Upstream: GNU C Library `elf.h`
  - License style: LGPL-2.1-or-later, as embedded in the file
  - Distribution note: ship the corresponding LGPL notice text with products
    that redistribute this header or binaries built from it

- `boot/include/elf.h`
  - Scope: XJ380-specific UEFI loader declarations and segment-copy helpers
  - Provenance: separate project code; this file is not the GNU C Library
    `elf.h` and must not be used as a substitute for its LGPL notice

- `third_party/litehtml`
  - Upstream: litehtml
  - License style: BSD-3-Clause
  - See: `third_party/litehtml/LICENSE`

- `third_party/mbedtls-src`
  - Upstream: Mbed TLS
  - License style: Apache-2.0 OR GPL-2.0-or-later
  - Project intent: consume Mbed TLS under Apache-2.0
  - See: `third_party/mbedtls-src/LICENSE`

- `third_party/lwext4`
  - Upstream: lwext4, revision `58bcf89a121b72d4fb66334f1693d3b30e4cb9c5`
  - License style: permissive file-level terms, including BSD-2-Clause, BSD-3-Clause, and an RSA MD4 notice
  - Project scope: permissive subset only; extent and xattr implementations are excluded
  - See: `third_party/lwext4/XJ380-NOTICE.md` and `third_party/lwext4/DISTRIBUTION-NOTICES.md`

- XFCE4 desktop packages staged through XBPS
  - Version set: XFCE 4.20 and the exact package revisions recorded in the manifest
  - License style: GPL-2.0, GPL-3.0, LGPL-2.0, and LGPL-2.1 variants
  - Distribution note: standard texts are installed in `/system/licenses/xfce4`
  - See: `resources/licenses/xfce4/MANIFEST.md`

- `liballoc-x86_64.a`
  - Source origin: downloaded by `Makefile` from the `plos-clan/liballoc`
    release URL
  - Compliance note: keep the upstream source and license text available when
    distributing builds that include this archive

## Locally rewritten code

The following files were rewritten in-tree to remove ambiguous inherited
provenance and are intended to be treated as project-local implementations:

- `include/dma.h`
- `driver/dma.cpp`
