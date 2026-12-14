# 在 XJ380 中运行 Wine x64

可选的 Wine 安装盘和本地测试镜像使用 Debian 的 Wine 10.0（`10.0~repack-6`）和 XJ380 的 Linux x86_64
兼容层。Wine 和 wineserver 都作为来宾中的用户进程执行。已验证文件管理器双击启动
Win64 图形程序，以及控制台程序的标准输出和退出码。普通系统镜像不随附 Wine。

## 构建带 Wine 的安装 ISO

在项目根目录使用仓库的 Ninja 入口。常规安装器和 Wine 依赖首次准备好以后，打包可以离线完成。

```sh
python3 tools/gen_ninja.py --out build.ninja
./ninja wine-fetch
./ninja installed.iso wine -j8
stat -c '%n %s bytes' XJ380-installer-wine.iso
sha256sum XJ380-installer-wine.iso
```

仓库入口将 `installed.iso wine` 和 `installer.iso wine` 解析为单个目标
`wine-installer-iso`，输出项目根目录下的 **XJ380-installer-wine.iso**。该目标使用
`/var/tmp` 下的独立暂存目录，保留普通的 `XJ380-installer.iso`，不会拉起虚拟机。
需要常规 UEFI 安装盘工具、XBPS 准备目录、Wine 缓存、支持 `pei-x86-64` 的 GNU binutils
（`strip`）和足够的暂存空间。此目标无需
MinGW。安装盘保留 Linux 工具链、XBPS 和桌面，另含 Wine、Xwayland、启动脚本及
Wine 自带的记事本。测试账号、ABI 探针、第三方便携程序及用户前缀均不随盘分发。

2026-12-14 的精简版为 1,235,447,808 字节（1,178.21 MiB），比前一版小 32.1%。
在 5 GiB 空白虚拟硬盘上完成安装并正常关机。离线核对的 10,139 条记录均与安装包匹配，
GPT、EFI 和 ext4 检查通过。移除安装介质后，固件通过已注册的 UEFI 启动项加载系统并进入登录界面。
可设置 `INSTALLER_ISO_OUTPUT` 将 Wine 安装盘另存到已有目录。大小随构建输入变化。

2026-12-13 的原版为 1,819,934,720 字节（1,735.625 MiB）。
当时使用 5 GiB 空白虚拟硬盘安装。关机后，10,139 条系统记录均与安装包匹配，GPT、EFI
和 ext4 检查通过。移除安装介质后，使用已注册的 UEFI 启动项进入系统，创建用户并登录。
在单核 KVM、3 GiB 内存、AHCI、宿主内存盘的安装副本上，首次双击记事本约 8 分 40 秒后
显示窗口，期间 Wine 自动重试一次。重启并复用同一用户的配置后，双击到窗口出现约 15 秒。
两次都已验证文字输入。以上为单次观测，磁盘和 CPU 配置会影响耗时。
自行分发镜像前须另行审查各软件包的许可证、源码提供义务和项目发布权限。

用下面的命令验证实际 ISO。验收工具将安装到新建的虚拟硬盘，在来宾关机后检查 GPT、
EFI、ext4 和系统包内各项内容，再用移除了安装介质的副本启动。输出目录应为全新目录。

```sh
python3 -B tests/run_installer_usb_qemu.py --source-iso XJ380-installer-wine.iso \
  --modes optical --install --cold-boot --accel kvm --target-bus ahci \
  --target-mib 5120 --timeout 1800 --work /var/tmp/wine-install
python3 -B tests/run_installed_gui_qemu.py --install-work /var/tmp/wine-install/optical \
  --work /var/tmp/wine-login --memory-mib 3072
```

## 从文件管理器打开 Windows 程序

1. 启动已安装 Wine 的系统或下方的独立测试镜像，创建普通用户并登录。打开桌面的 **Windows** 文件夹，
   或在文件管理器中进入 `/apps/Windows`。
2. 双击 **Notepad.exe**，按系统提示确认文件访问权限。首次启动会配置当前用户的
   Wine 环境，可能需要几分钟。配置完成后记事本会显示在独立的 XJ380 窗口中。
3. 用 `Ctrl+O` 打开已有文本文件。例如来宾中的 `/users/alice/note.txt` 对应
   `Z:\users\alice\note.txt`。修改后按 `Ctrl+S` 保存，再用 `Ctrl+N`、`Ctrl+O` 重新打开。
   桌面右下角的日志可用 `Ctrl+Alt+L` 切换。需要截图时先确认日志已隐藏。
4. 其他可信的 x86-64 Windows 程序可以放在用户目录中直接双击。保留程序随附的 DLL
   和资源文件。也可从文件管理器创建桌面快捷方式。程序以原有 Visitor 权限启动。

遇到“未安装 Wine”时确认使用的是带 Wine 的安装盘或独立测试镜像。文件管理器检查 PE32+ 文件头、
架构、节表及入口，拒绝 DLL、32 位程序和不支持的格式。通过检查只说明可以交给 Wine 尝试，
无法保证程序本身安全或兼容。只运行可信软件，Z 盘可访问当前用户有权读取或修改的来宾文件。
应用诊断保存在 `$HOME/.xj380-linux-gui/application-<PID>.log`，首次配置诊断见
`$HOME/wine-data/wineboot.log`。

## 实测范围

### 新用户首次启动

2026-12-14 在同一版 XJ380 内核和相同的桌面环境上各测一次。使用单核 KVM、3 GiB 内存、
USB 键鼠、NVMe、宿主内存盘上的 ext4 镜像。两个用户前缀均为空，从桌面快捷方式启动
Wine 记事本。用宿主单调时钟轮询串口，从首次执行 `wine64` 计到首个 721×512 窗口帧。

| Wine 模块 | 暂存的 Wine 文件总量 | 首次执行到窗口首帧 |
| --- | ---: | ---: |
| 原始包 | 761,920,776 字节 | 202.73 秒 |
| 移除调试数据后 | 177,555,708 字节 | 63.13 秒 |

本轮等待时间缩短 68.9%。此处只比较相同测试环境下的首次启动，不能直接与上面的 AHCI 安装盘耗时比较。
另在四核 KVM、NVMe 的独立测试镜像上，从文件管理器启动的同一计时区间为 109.37 秒。
该次与安装器验证并行执行，保存、重新打开和追加写盘均通过。
构建时仅处理已校验的 Debian `libwine` 包中带 Wine 标记的内置模块。对 733 个模块移除调试数据，
减少首次创建前缀时复制的数据量。校验加载段、入口、数据目录、权限及资源内容，保留原始包和前后哈希。
已有用户前缀不会被构建脚本重写。

#### ext4 连续写入优化

2026-12-14 使用相同的精简版 Wine、单核 KVM、3 GiB 内存和 NVMe 重新对照。每次都在宿主
内存盘上新建 3650 MiB 的系统镜像，从空用户前缀启动桌面记事本快捷方式。每种配置测一次，
从串口首次观察到 `wine64` 执行计到记事本首个 721×512 窗口帧提交。读写次数取同一时段
QEMU `info blockstats` 的差值，包含来宾其他进程的磁盘活动。

| 配置 | 首帧 | 虚拟盘读请求 | 虚拟盘写请求 |
| --- | ---: | ---: | ---: |
| 优化前 | 64.21 秒 | 87,086 | 84,728 |
| ext4 合并事务、减少旧块读取并加快空闲块查找 | 48.45 秒 | 46,191 | 55,258 |
| 同时将 ext4 普通文件的单次用户缓冲区上限提高到 128 KiB | 47.10 秒 | 44,603 | 44,632 |

本轮首次开窗用时缩短 26.6%。Wine 仍为当前用户创建前缀、安装完整的内置组件并生成注册表。
4 KiB ext4 卷的日志空间充足时，单次文件增长事务最多写入 128 KiB 对齐数据。提交仍先校验
事务和日志，再持久化检查点。较小的日志和 1、2 KiB 块的卷保留原来的事务上限。

另用 2370 MiB 的独立 Wine 测试盘，从文件管理器双击记事本，两次空前缀启动分别测到
47.81 和 45.82 秒。第一轮打开文件时路径多输入了一个字符，手动纠正后完成。第二轮
全程自动完成，两次保存后均从 ext4 读回预期内容。输入偶发重复仍需继续验证。

### 桌面及控制台

2026-12-13 用 QEMU/KVM 和 USB 键鼠在单核 NVMe、四核 AHCI 两种配置上分别验证了从
新用户登录、双击 Windows 目录和记事本，到打开、修改、保存、重新打开、追加保存的完整流程。
两轮都从 ext4 读回了各自生成的唯一文本和追加内容。另在单核测试盘上重新启动并登录，
复用已有前缀，关闭记事本后再次双击也能打开。图形样例来自 Wine 包内的原版
`notepad.exe`。WoW64、联网、音频、硬件加速和其他应用的兼容性仍需单独验证。

第一阶段在 QEMU/KVM 上使用相同的 XJ380 内核和两个独立的空前缀完成控制台冷启动验收。
两份来宾磁盘都放在宿主内存文件系统中，来宾使用 ext4。两轮均在 Wine 的首次等待期限内完成初始化。

| 虚拟 CPU 和磁盘 | Linux ABI | 前缀初始化 | cmd.exe | hello.exe | wineserver -w |
| --- | --- | --- | --- | --- | --- |
| 1 核 NVMe | 7/7 | 退出 0 | 输出正确，退出 0 | 10/10 输出正确且退出 42 | 退出 0 |
| 4 核 AHCI | 7/7 | 退出 0 | 输出正确，退出 0 | 10/10 输出正确且退出 42 | 退出 0 |

这两组结果覆盖了重定向到文件的标准输出。交互式 Windows 终端、普通磁盘的启动耗时和
其他应用的兼容性需独立验证。串口仍会报告系统调用 203，Wine 也会提示无法获取完整的处理器拓扑。

## 第三方 Win64 应用

以下应用在无网卡的 XJ380 测试虚拟机内使用普通桌面快捷方式和独立窗口运行。
第三方应用均只放入临时用户目录，不进入安装盘。

| 软件 | 实测操作 |
| --- | --- |
| [Notepad++ 8.9.9.1](https://github.com/notepad-plus-plus/notepad-plus-plus/releases/tag/v8.9.9.1) | 打开 Python 文件、语法高亮、展开文件菜单、补全框弹出后连续输入 `class`、保存并从 ext4 读回 |
| [SumatraPDF 3.6.1](https://www.sumatrapdfreader.org/download-free-pdf-viewer) | 打开两页 PDF、最大化、按页宽缩放、末页和首页切换 |
| [7-Zip 26.06](https://github.com/ip7z/7zip/releases/tag/26.06) | 打开 ZIP、测试归档、解压并逐字节核对 `hello.txt` |
| [PuTTY 0.85](https://the.earth.li/~sgtatham/putty/0.85/sha256sums) | 保存并重新加载会话，从用户注册表核对主机名。未连接 SSH 服务 |
| [FocusWriter 1.9.1](https://gottcode.org/focuswriter/) | 打开、编辑、加粗并保存 RTF，重启虚拟机后重新打开、追加和保存，已读回两次写盘内容 |

FocusWriter 的两次会话均在保存后观察到 `wineserver64` 以 1 退出，日志出现
`malloc(): unaligned tcache chunk detected`。日志可能由多个子进程共享，报错来源仍待定位。
长时间编辑尚不可靠。办公软件测试仅覆盖这款 RTF 编辑器，未验证 Office 套件、插件和在线服务。

### 复测编辑器和 PDF 阅读器

使用官方 x64 便携 ZIP 复测。下载包仅存入本地缓存，运行器先核对固定的 SHA-256，
再解压到一次性测试用户的目录。预留约 3.6 GiB 测试盘和独立的临时暂存空间。

```sh
mkdir -p out/wine/m3/apps
curl -fL https://github.com/notepad-plus-plus/notepad-plus-plus/releases/download/v8.9.9.1/npp.8.9.9.1.portable.x64.zip \
  -o out/wine/m3/apps/npp.zip
curl -fL https://www.sumatrapdfreader.org/dl/rel/3.6.1/SumatraPDF-3.6.1-64.zip \
  -o out/wine/m3/apps/sumatra.zip
TMPDIR=/var/tmp WINE_ACCEL=kvm WINE_DISK_BUS=nvme python3 -B tests/run_wine_apps_qemu.py \
  --cache out/wine/m3/apps --output /tmp/wine-apps
```

该脚本依赖已构建的 `all`、常规 Linux 安装环境和 `wine-fetch` 缓存。它在默认
1280×768 桌面验证写盘内容，并用两页 PDF 不同的色块验证实际翻页。检查输出目录的
`result.json`、`saved.txt`、`completion.png`、`first.png`、`last.png` 和 `back.png`。
图形运行器在登录后先按一次 `Ctrl+Alt+L` 关闭日志。测试磁盘含固定测试账号，仅供本地验证。

### 复测解压、会话配置和文字处理

以下命令先下载固定哈希的官方测试包，再启动交互式虚拟机。宿主以独立进程调用同样校验过的
Linux `7zzs` 解包 7-Zip 安装程序。FocusWriter 保留 Qt 插件和英文词典。使用新的输出目录。

```sh
python3 -B tests/wine_productivity.py --fetch out/wine/m4/apps
TMPDIR=/var/tmp WINE_ACCEL=kvm WINE_CPUS=1 WINE_DISK_BUS=nvme \
  python3 -B tests/run_wine_productivity_qemu.py --output /var/tmp/wine-productivity
```

1. 使用临时账户 `runtimeprobe` 和密码 `wine123` 登录。按 `Ctrl+Alt+L` 隐藏日志。首次启动时按提示批准文件访问。
2. 双击 **zip**，打开 `Z:\users\runtimeprobe\sample.zip`。选择 **Test**，确认未报错，
   再将 `hello.txt` 解压到 `Z:\users\runtimeprobe\`。
3. 双击 **putty**，将主机名设为 `xj380.invalid`，保存会话 `xj380demo`。
   清空主机名，选中该会话并点击 **Load**，检查主机名恢复。无需建立连接。
4. 双击 **office**，用 `Ctrl+O` 打开 `Z:\users\runtimeprobe\letter.rtf`。全选并替换为标题
   `XJ380 Desktop Notes`，正文包含 `The quick brown fox jumps over the lazy dog.` 和
   `0123456789`。可将标题加粗。用 `Ctrl+S` 保存，退出后关闭来宾。

运行器在 QEMU 退出后从 ext4 检查解压文件、注册表会话和 RTF 文本。
可用以下命令只读复查已停机的测试盘。`PASS` 仅表示三项写盘内容匹配。

```sh
python3 -B tests/run_wine_productivity_qemu.py --output /var/tmp/wine-productivity --verify
```

## 构建与启动独立测试磁盘

准备常规 XJ380 构建环境、ext4 镜像工具、Clang、MinGW-w64 的 x86_64 GCC 和 binutils、
`dpkg-deb`、`zstd`、QEMU 和 OVMF。可用 `MINGW_CC` 和 `MINGW_OBJDUMP` 指定交叉工具路径。
在仓库根目录执行以下命令。存在 `.dontclean` 时先等待当前工作区使用者完成操作。

```sh
python3 tools/gen_ninja.py --out build.ninja
./ninja -f build.ninja wine-fetch
./ninja -f build.ninja wine-image -j8
./ninja -f build.ninja wine -j8
```

`wine-fetch` 下载并校验 Wine、终端、Xwayland 和七个 X11 扩展库。备齐缓存和项目常规依赖后可离线打包。
`wine-image` 只生成独立的 2370 MiB GPT 镜像，`wine` 还会启动 QEMU。默认镜像为
`out/wine/XJ380-wine-gui.img`，与第一阶段的 `out/wine/XJ380-wine.img` 各自独立。
同名的 `.wine.json` 记录输入哈希。已有镜像无记录或记录过期时，
构建会停止以保护用户数据。此时给两条命令指定相同的新 `WINE_IMAGE` 路径。避免将镜像放在
WSL 的 Windows 挂载目录，首次安装需要频繁同步文件，推荐使用宿主本地 Linux 文件系统。

默认 QEMU 无网卡，4 个虚拟 CPU，3072 MiB 内存，优先使用 KVM。可设置 `WINE_ACCEL=auto|kvm|tcg`、
`WINE_CPUS`、`WINE_MEMORY_MIB`、`WINE_DISK_BUS=ahci|nvme`、`WINE_DISPLAY` 和 `WINE_QEMU`。
默认磁盘总线为 AHCI。显式选择 NVMe 也保留 QEMU 的 writeback 缓存和来宾刷盘。

## 在 BusyTerm 中试运行

以下完整示例适用于独立测试磁盘。通过安装 ISO 安装的系统可跳过 `wine-abi`、
`hello.exe` 和对应的退出码检查。正常创建用户并登录，打开一个新的 BusyTerm。以下脚本在当前 Bash 会话设置 Wine 环境，
清除显示和动态加载器覆盖变量。用独立终端执行，结束后关闭该终端即可。

```bash
. /apps/wine-tests/console.sh
/apps/wine-tests/wine-abi
"$WINELOADER" --version
"$WINESERVER" --version
wine_init
"$WINELOADER" cmd.exe /c echo XJ380_CMD_OK
"$WINELOADER" /apps/wine-tests/hello.exe
echo "$?"
"$WINESERVER" -w
```

确认 ABI 最后一行是 `WINE_ABI_DONE failed=0`，两个版本都是 10.0，`wine_init` 成功后再运行
后续命令。预期依次看到 `XJ380_CMD_OK`、`XJ380_WINE_OK` 和 `42`。42 是测试程序约定的成功码。
每次打开新终端先加载脚本。已有前缀时可直接执行 `"$WINELOADER" /path/to/trusted.exe`。

首次启动会由当前用户创建私有目录 `$HOME/wine-data`。前缀放在 ext4 的
`$HOME/wine-data/prefix`，Wine 会创建注册表、驱动器链接并安装数百个 PE 文件。
Debian 的 `user32.dll` 引用 MinGW 的 `zlib1.dll`，脚本会将锁定包中的该 DLL 补入
`drive_c/windows/system32`。首次安装可能耗时数分钟。
[Wine 10 的首个客户端](https://github.com/wine-mirror/wine/blob/wine-10.0/dlls/ntdll/unix/env.c#L1554-L1558)
等待启动事件的上限为五分钟。只有同时出现超时诊断和退出码 53 时，`wine_init` 才会先等
`wineserver -w` 结束，再尝试一次初始化。首次诊断保存在 `$HOME/wine-data/wineboot.log`。
如仍报错，请检查该日志和终端输出。无显示环境时可能出现窗口、OLE 和设备相关诊断。

## 自动验收

先完成 `wine-fetch` 和 `./ninja -f build.ninja all -j8`。下例分别验证桌面和控制台。
输出目录必须尚不存在。预留每份镜像约 2.4 GiB，另为临时 staging 预留至少 1.2 GiB。
内存盘空间有限时可将 `TMPDIR` 和输出目录分别放到空间充足的本地磁盘。

```sh
python3 -B -m unittest discover -s tests -p 'test_wine_*.py'
PYTHONPATH=.:tests python3 -B -m unittest test_guest_ext4 test_executable_launch test_keyboard_shortcuts
WINE_ACCEL=kvm python3 tests/run_wine_gui_qemu.py --output /tmp/wine-gui-4cpu --cpus 4
WINE_ACCEL=kvm WINE_DISK_BUS=nvme python3 tests/run_wine_gui_qemu.py --output /tmp/wine-gui-1cpu --cpus 1
WINE_ACCEL=kvm python3 tests/run_wine_qemu.py --output /tmp/wine-4cpu --cpus 4
WINE_ACCEL=kvm WINE_DISK_BUS=nvme python3 tests/run_wine_qemu.py --output /tmp/wine-1cpu --cpus 1 --timeout 3600
```

两个运行器每次都创建新系统盘并预置测试账户。图形测试使用镜像自带的 Windows 文件夹，
仅固定桌面图标的位置，在默认 1280×768 桌面通过鼠标和键盘操作。它核对文件管理器、
Linux GUI 启动器、Xwayland 和 Wine 的启动顺序，并检查两次实际写盘结果。
`result.json` 的 `wine_to_window_seconds` 记录从检测到 Wine 首次执行到记事本首帧的秒数。输出包括
`file-manager.png`、`reopened.png`、`note.txt`、`serial.log` 和 `result.json`。

控制台测试经桌面登录、打开 BusyTerm，收集串口、
截图、命令输出及退出码。用 `--timeout` 指定进入终端后的秒数，默认 1800。
`--repeats` 支持 1 至 10，正式验收使用默认的 10。最终检查 `result.json` 中的 `status`。

1. 七项 ABI 探针分别验证相对路径 Unix 套接字及重绑、跨进程文件描述符传递、记录锁、
   固定地址无覆盖映射、共享数据页、线程 GS 和信号上下文恢复。
2. 验证 Wine 和 wineserver 的版本、初始化返回值、注册表及 C 盘链接，再检查 `cmd.exe` 的输出。
3. 运行仅导入 KERNEL32 的 PE32+ 文件。它检查进程 ID，通过 `WriteFile` 写出带 CRLF 的标记，
   再调用 `ExitProcess(42)`。逐次检查输出、退出码以及是否出现 DLL 导入或加载器初始化错误，
   等待 wineserver 退出并核对本轮唯一完成标记。

运行器经 QEMU 监视器退出，未覆盖正常关机或重启后的持久性。自动化测试盘含固定测试凭据，
仅供本地使用。手动镜像不预置该账号。Wine 默认的 Z 盘可以访问来宾的文件系统，
只运行可信程序，避免使用敏感数据。

## 实现边界

- `OpenXJ380/kernel/syscall/sys.cpp` 在内存操作锁内检查 `MAP_FIXED_NOREPLACE` 冲突，
  覆盖已保留的 VMA 和页表中已映射的页面。碰到冲突返回 `EEXIST`。
- Linux 的流式和顺序包 Unix 套接字可在运行时 tmpfs 上创建路径节点，按 inode 连接。
  解除目录项后旧连接仍然可用。原生监听器、抽象名称、数据报和其他文件系统沿用原有机制。
- Wine 的八个附加包锁在 `tools/wine_runtime.lock.json`，提取时不执行包维护脚本。
  镜像内 `/system/licenses/wine-acceptance/` 保存版权材料、文件哈希、ELF 依赖与省略的插件清单。
  动态加载的可选功能仍可能缺少运行库，例如 GnuTLS。发布前需单独审核依赖、许可证和源码提供义务。
- 常规 `all`、`vdisk`、安装盘和发布镜像不引入 Wine。图形版沿用
  [X11 集成](X11.md) 的私有 Xwayland 会话和共享内存显示路径。`tools/wine_x11.py`
  从既有锁文件选取七个扩展库，清单和许可保存在 `/system/licenses/wine-acceptance/x11/`。
- 文件管理器和桌面快捷方式通过共享 xapi 将绝对路径、原始参数逐项交给
  `/usr/bin/xj380-wine`，无需将路径拼进 shell 命令。xHCI 保留左右修饰键的 USB HID
  编码。键盘端点最多同时排队八份独立的 HID 报告，按顺序处理按下和释放事件。
- X11 菜单和补全列表使用相对于当前所属窗口的弹出窗口，不单独加入程序坞或抢占键盘焦点。
  普通对话框仍能获得焦点，关闭后尝试恢复所属窗口。弹窗位置在创建时确定，尚未处理打开后随父窗口移动。
