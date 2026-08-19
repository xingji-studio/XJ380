# XFCE4 License Manifest

This directory contains the GNU license texts required by the XFCE4 desktop
packages currently staged in the XJ380 root filesystem. Package versions and
license expressions were read from the XBPS database in `Bf/xbps-root` on
2026-07-30.

The `-only` and `-or-later` distinctions are recorded in the table below; both
use the corresponding GNU license version text stored in this directory.

| Package | Installed version | XBPS license expression |
|---------|-------------------|-------------------------|
| `xfce4` | `4.20_2` | `GPL-2.0-or-later` |
| `xfce4-appfinder` | `4.20.0_1` | `GPL-2.0-or-later` |
| `xfce4-panel` | `4.20.7_1` | `GPL-2.0-or-later` |
| `xfce4-session` | `4.20.4_1` | `GPL-2.0-or-later` |
| `xfce4-settings` | `4.20.4_1` | `GPL-2.0-only` |
| `xfconf` | `4.20.0_1` | `GPL-2.0-only, LGPL-2.0-only` |
| `xfdesktop` | `4.20.2_1` | `GPL-2.0-or-later` |
| `xfwm4` | `4.20.0_1` | `GPL-2.0-or-later` |
| `xfwm4-themes` | `4.10.0_4` | `GPL-3.0-or-later` |
| `xfce4-power-manager` | `4.20.0_1` | `GPL-2.0-or-later` |
| `xfce4-terminal` | `1.2.0_1` | `GPL-2.0-or-later` |
| `xfce4-taskmanager` | `1.6.0_1` | `GPL-2.0-or-later` |
| `Thunar` | `4.20.9_1` | `GPL-2.0-or-later, LGPL-2.1-or-later` |
| `thunar-volman` | `4.20.0_1` | `GPL-2.0-or-later` |
| `exo` | `4.20.0_1` | `GPL-2.0-or-later, LGPL-2.1-or-later` |
| `parole` | `4.20.0_1` | `GPL-2.0-or-later` |
| `ristretto` | `0.14.0_1` | `GPL-2.0-or-later` |
| `mousepad` | `0.7.0_1` | `GPL-2.0-or-later` |
| `xfce4-notifyd` | `0.9.7_1` | `GPL-2.0-or-later` |
| `xfce4-screensaver` | `4.20.2_1` | `GPL-2.0-or-later` |
| `tumbler` | `4.20.1_1` | `GPL-2.0-or-later` |
| `xdg-user-dirs-gtk` | `0.14_1` | `GPL-2.0-or-later` |
| `upower` | `1.91.3_2` | `GPL-2.0-or-later` |
| `elogind` | `252.39_1` | `GPL-2.0-or-later, LGPL-2.0-or-later` |
| `xfce-polkit` | `0.3_2` | `GPL-2.0-or-later` |
| `garcon` | `4.20.0_1` | `LGPL-2.0-or-later` |
| `libxfce4panel` | `4.20.7_1` | `GPL-2.0-or-later` |
| `libxfce4ui` | `4.20.2_1` | `LGPL-2.0-or-later` |
| `libxfce4util` | `4.20.1_1` | `LGPL-2.0-or-later` |
| `libxfce4windowing` | `4.20.6_1` | `LGPL-2.1-or-later` |

## License Texts

| File | SHA-256 | GNU source |
|------|---------|------------|
| `GPL-2` | `edaef632cbb643e4e7a221717a6c441a4c1a7c918e6e4d56debc3d8739b233f6` | `https://www.gnu.org/licenses/old-licenses/gpl-2.0.txt` |
| `GPL-3` | `3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986` | `https://www.gnu.org/licenses/gpl-3.0.txt` |
| `LGPL-2` | `cc535c21133c895b56b374c8a1dc1eb948d99003ed2b47372069456b62f42b24` | `https://www.gnu.org/licenses/old-licenses/lgpl-2.0.txt` |
| `LGPL-2.1` | `20e50fe7aae3e56378ebf0417d9de904f55a0e61e4df315333e632a4d3555d95` | `https://www.gnu.org/licenses/old-licenses/lgpl-2.1.txt` |

## Distribution Scope

These files provide the standard license terms only. A complete binary release
process must also preserve package-specific copyright notices and provide the
corresponding source for the exact GPL/LGPL package versions, including any
XJ380 modifications and relevant build scripts. This manifest is limited to
the XFCE4 desktop set and is not a complete license inventory for XJ380.
