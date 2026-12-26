# KDE Plasma 桌面

KDE 是通过 XBPS 安装的独立 Linux 用户空间桌面。原生登录继续负责账户认证；
登录后通过 linux-gui 启动 Plasma。显式选择 `kde` 时，当前分支试用 KWin 的 DRM 直接接管路径。
软件包中的 GPL/LGPL 组件作为独立用户空间程序及其库运行，没有引入内核或专有应用链接。

## 准备和选择

在仓库根目录执行：

```sh
./ninja prepare
./ninja all -j4
./ninja vdisk
```

prepare 的默认 IMAGE_KDE=1 会安装 `resources/desktop/plasma-packages.txt`，
包括 kde-plasma、Konsole、Dolphin、D-Bus、Mesa、Qt Wayland、wayland-utils 和字体。
准备目录默认为 Bf/xbps-root，包缓存位于 Bf/xbps-cache。
2026-12-06 实际完成 666 个包的安装/配置，Plasma workspace 和 KWin 为 6.8.4_1；
准备目录约 3.4 GiB，测试 ext4 镜像约 5.1 GiB。包版本由所用仓库决定。

新 root 的 `/config/desktop/session` 默认为 `kde`，写入 `native` 可选择原生桌面和 dock；
下次启动读取，允许末尾换行。配置缺失或其他内容默认选择 KDE。
暂存已有 root 时保留管理员的 session 文件，不覆盖选择。

只生成原生小镜像：

```sh
IMAGE_KDE=0 ./ninja prepare
IMAGE_DESKTOP=native ./ninja vdisk
```

IMAGE_KDE 控制下载的包组，IMAGE_DESKTOP 控制新 root 的桌面选择及普通 vdisk 是否包含 Linux 用户空间；
也可以保留 KDE 包而选择 native。complete 始终包含 Linux 兼容环境。
prepare 会重建准备目录，镜像生成会重制对应镜像；它们都不是现有安装的在线升级操作。

若镜像缺少 `/usr/bin/startplasma-wayland`，或启动器进程创建立即失败，图形服务回退到原生桌面。
Plasma 已启动后退出的自动恢复尚未实现，可将配置改为 native 后重新启动。

## 启动路径与日志

`/usr/bin/xj380-plasma-session` 检查运行目录、Wayland 连接及必要程序，
每次先运行 XBPS `wayland-utils` 提供的 `/usr/bin/wayland-info`，
再启动独立会话总线并执行 startplasma-wayland。
探测使用 linux-gui 提供的 `WAYLAND_DISPLAY` 和 `XDG_RUNTIME_DIR`，枚举的是原生宿主，
不是稍后由 KWin 创建的会话显示。探测后清除宿主显示变量，保留运行目录。输出及退出码保存在同次 `application-*.log` 中，
由 `[xj380-wayland-info] phase=host begin` / `exit=<状态>` 标记包围。
使用 `timeout -k 2s 10s` 限定探测时间；失败、超时或缺少工具时记录原因，仍继续启动 KDE。
此超时依赖来宾的信号与等待实现，宿主测试不能代替来宾验证。
旧暂存根需通过 XBPS 补装 `wayland-utils` 并重新生成镜像；仅更新仓库启动器不会改变旧镜像。
接口枚举成功只能确认连接及已公布协议，不能证明协议完整或桌面已经可用。
`/etc/xdg/startkderc` 使用 `[General] systemdBoot=false` 选择 Plasma 的普通进程启动路径；
已有文件保持原样。原生桌面选择在 /config，KDE/D-Bus 等 Linux 配置继续在 /etc。
KDE 仍按普通账户和现有应用权限运行，没有额外可信角色或权限绕过。

应用输出见 `/users/<账户>/.xj380-linux-gui/application-*.log`，
内核启动、进程和 syscall 诊断见宿主串口日志。
测试程序 `tests/run_kde_qemu.py --artifact-dir <新目录> --image-only`
可生成独立测试镜像而不启动 QEMU；专用测试账户 kdeprobe，密码 kde123。
去掉 image-only 可由测试程序启动并采集日志；交互式测试也可以自行启动 QEMU。

## 当前验证边界

包安装、完整构建、镜像生成已完成。实际人工启动日志
`out/kde-plasma-syscalls/manual-serial.log` 确认登录、原生 Wayland/Xwayland、D-Bus、
plasma_session、kwin_wayland_wrapper、kwin_wayland 均已启动。
这一镜像已加入 waitid（247）和 pidfd_open（434），两项未知调用不再出现，
但 KWin 仍在同一位置发生用户态空指针页错误；另记录 147/144 缺失。
随后补充 144/146/147，尚未运行新镜像。

将 RIP 对照镜像中的实际 ELF 后，文件偏移 `0x22ae45` 对应
`libQt6Gui.so.6.11.2` 的 `mov (%rsi),%rax`；RSI=0。
此处两个可见调用点分别位于 Qt 的平台集成创建和主题变更处理路径，
其参数来自 `QGuiApplicationPrivate::platform_theme`。仅凭寄存器还无法区分具体调用路径。
`[linux-fault] offset` 是映射文件偏移，不是模块相对虚拟地址。

只读提取的应用日志保存在 `out/kde-plasma-syscalls/manual-application-2.log`，
其中报告 Wayland 平台插件不可用、Xauthority 创建失败及 D-Bus/inotify 错误。
实际镜像内 Wayland/KDE 主题插件存在，ELF 依赖闭包检查通过；这些检查没有验证来宾运行时
能否枚举目录、读取插件元数据、装载库或正确完成 Qt 初始化。
因此当前没有“完整可用 KDE 桌面”或“PF 已修复”的验证结论。
桌面、输入、Konsole/Dolphin 和多次应用启动仍需复测。
包安装成功、exec 标记或测试程序的 ATTEMPTED 状态都不能代替桌面可用性验证。

## KWin 直接接管显示：DRM 移植

`driver/drm/xj380_drm.cpp` 从 `origin/code-cube` 的固定模式和 GOP 显示路径移植，
来源为 `4d27272546b294a2674401c4a23d8c61766dbcd0`。当前步骤已接入内核构建，
提供线性 dumb buffer 布局校验、独占的 DRM master 状态和每个打开文件的 page flip 完成队列。
GOP 路径只确认拷贝完成，不提供真实硬件 vblank。显示后端负责排空原生呈现并取得 scanout
所有权，完成或失败后必须能归还给原生桌面；不能让两个显示路径同时写到屏幕。

把 `/config/desktop/session` 设为 `kms-test` 并重启可启用单独的 GOP 诊断路径。
原生登录和桌面仍然启动；登录后发布 `/dev/dri/card0`，仅允许活动 Admin 会话的
非受限 Admin 进程打开。持有 DRM master 时，原生 fbdev、串口叠层及原生窗口
输入投递让出屏幕；释放后丢弃接管期间积压的输入，并重绘原生桌面。
`kms-test` 不影响常规桌面和安装器的启动选择。

旧分支的 XFCE4 还依赖 evdev、设备发现和 `seatd-launch`。本诊断不验证
KWin、GBM、输入交接或硬件加速；通过后再接 seat/evdev 和 KWin 的 DRM 后端。
`/dev/dri/renderD128` 是渲染节点，不是 KMS 节点。

来宾基线（2026-12-19）：`serial-kde-kms-test.log` 显示固定模式为
`1280x768`、`kms-probe` 退出 0，原生输出恢复。人工观察到两色正确，无可见畸变或撕裂；
这不是对硬件 vblank 或加速性能的验证。后续探针还检查镜像内 libdrm
`drmIsMaster()` 所依赖的 `AUTH_MAGIC(0)` 返回值，不提供旧式 magic 授权。

不启动 QEMU 的检查：

```sh
ASAN_OPTIONS=detect_leaks=0 python3 -B -m unittest discover -s tests -p test_drm_kms.py
python3 -B -m unittest discover -s tests -p test_fbdev_output.py
./ninja all out/kms-probe.elf
```

制作只含原生桌面和探针的本地诊断镜像（输出目录必须是新的，不启动 QEMU）：

```sh
IWLWIFI_FIRMWARE=0 python3 -B tests/run_kde_qemu.py --image-only --desktop kms-test \
  --artifact-dir out/kms-test-image
mv -n out/kms-test-image/system.img XJ380-kms-test.img
```

账号为 `kdeprobe` / `kde123`（仅供此测试镜像使用）。使用 QEMU 默认 VGA，
不要加 `virtio-vga-gl`。探针应显示约 1.5 秒蓝色棋盘格、约 1.5 秒绿色棋盘格，
然后恢复原生桌面。串口应有 `display DRM: /dev/dri/card0 fixed mode`、
`Process kms-probe exit with code 0` 和 `display DRM: native output restored`。
探针退出码：1–3 = 打开或枚举，4–5 = FD 隔离或 master，6–9 = dumb buffer 或 mmap/ADDFB，
10–11 = dup 或 modeset，12–16 = 翻页事件，17–18 = 释放或解除映射，
19 = libdrm 的 master 判断契约。

```sh
qemu-system-x86_64 -machine q35 -cpu max -m 4096 -smp 4 \
  -bios OVMF.fd -display gtk -no-reboot -nic none \
  -serial file:serial-kde-kms-test.log \
  -drive if=none,id=system,format=raw,file=XJ380-kms-test.img,cache=writeback \
  -device ahci,id=ahci -device ide-hd,bus=ahci.0,drive=system,bootindex=0
```

### 独立 KWin DRM 诊断

`kde-drm-test` 使用准备好的 XBPS KWin。原生登录后启动单独的 KWin，
不连接系统原生 Wayland，不启动 Plasma 或 Xwayland，也不代装 logind 服务。
只有属于当前登录实例且未受限的 Admin 进程可打开 `card0`。
第一次打开获得 DRM master；首个有效帧才取得 GOP。关闭最后一个 master 描述符
归还原生输出。该模式只对私有测试镜像启用，不替换 `kde`。

```sh
./ninja all out/drm-identity-probe
IWLWIFI_FIRMWARE=0 python3 -B tests/run_kde_qemu.py --image-only --desktop kde-drm-test \
  --artifact-dir out/kde-drm-identity
mv -n out/kde-drm-identity/system.img XJ380-kde-drm-identity.img
```

用默认 VGA 启动（不加 `virtio-vga-gl`），账号 `kdeprobe` / `kde123`。
串口分别用 `display DRM: primary master` 和 `display DRM: first scanout`
区分设备打开和实际出屏。45 秒后测试会请求退出，将最后 48 行 KWin 日志写回串口；
完整日志路径由 `[xj380-kwin-drm] exit=` 打印。单看 KWin 的进程启动
或黑色背景不算直出成功。此模式还未接 evdev，不能测试 KWin 内的键鼠。

首次来宾诊断打开了 `card0` 并枚举出 `Virtual-1`；Mesa 初始化了 llvmpipe，
但 KWin 没有为输出匹配到渲染设备，也不接受强制 QPainter。镜像内的
`libkwin.so.6.8.4` 文件偏移 `0x38db2b` 是
`OutputLayer::setOutput()` 中读取空对象 `+0xf0` 的指令，不是 KMS 拷贝故障。

新诊断镜像为 GOP 主节点发布只读的 `/sys/dev/char/226:0` 平台设备元数据，
不冒充 PCI，也不将 GOP 和 VirGL 渲染节点配对。启动器不再强制 QPainter，
并在 KWin 前使用来宾的 libdrm 对 `drmGetDevice2()` 与 `drmGetDevices2()`
做一致性检查。串口 `[xj380-kwin-drm] libdrm preflight exit=0` 只表示设备
身份匹配；KWin 是否成功合成仍以 `display DRM: first scanout` 为准。

## Qt 最小诊断

`tests/linux_qt_probe.cpp` 是独立的 Linux 用户态程序，输出逐行 JSON，并在构造
QGuiApplication 之前刷新 begin 标记。它对照 `/proc/self/exe`、Qt 和 argv[0] 的路径，
报告插件目录枚举、元数据及可选 dlopen 结果；GUI 模式还访问 styleHints。
加载器作为命令直接执行 ELF 会改变 `/proc/self/exe`，不能用这种宿主运行方式证明来宾路径正确。

编译需要宿主 Qt6 开发头文件，链接使用准备好的来宾库，不把 Qt 链入内核或原生应用：

```sh
qt_root="$PWD/Bf/xbps-root"
clang++ -std=c++17 -fPIC -DQT_NO_VERSION_TAGGING -O1 -g -fno-omit-frame-pointer \
    $(pkg-config --cflags Qt6Gui) tests/linux_qt_probe.cpp \
    -L"$qt_root/usr/lib" "-Wl,-rpath-link,$qt_root/usr/lib" \
    -l:libQt6Gui.so.6 -l:libQt6Core.so.6 -o /tmp/linux-qt-probe
python3 tests/run_kde_qemu.py --artifact-dir out/kde-qt-new --image-only \
    --qt-probe /tmp/linux-qt-probe
```

优先使用与来宾匹配的开发头文件；QT_NO_VERSION_TAGGING 本身不证明 ABI 兼容。
本次实际宿主头文件为 6.12.1，探针使用的公开 API 已在暂存的 Qt 6.11.2 库上执行验证：
核心/插件加载、offscreen GUI、offscreen 加 KDE 主题三个宿主用例均退出 0。
这只建立宿主对照，未验证 XJ380 内核下的行为。

`--qt-probe` 只修改此测试器自己的新暂存根，先校验探针、timeout、平台/主题插件的
ELF 依赖，再安装诊断会话。它分别启动 core、offscreen、Wayland 探针，然后执行原始
Plasma 会话；单个探针失败后继续，使用 timeout 限定单项运行时间。
QT_DEBUG_PLUGINS 和指定 Qt 日志类别只在诊断会话开启，不改变正式镜像默认配置。

本次独立诊断镜像为 `out/kde-plasma-qt-diagnostic/system.img`，账户仍为 kdeprobe/kde123。
编译命令、宿主对照结果和依赖清单位于同目录的 qt-probe-build.json、host-results.json、
qt-diagnostic.json。人工启动时将磁盘路径替换为此镜像，并将串口写入该目录的
manual-serial.log；应用日志仍位于 `/users/kdeprobe/.xj380-linux-gui/application-*.log`。
内核新增 `[linux-fault-stack]`，在详细错误转储前输出 RSP 附近 16 个字和有效位图，
用于区分上述调用点；这些字是栈快照，不是已展开的调用栈。

## timeout 阻塞修正（2026-12-08）

上述诊断镜像的人工日志显示 timeout 反复调用未实现的 rt_sigsuspend(130)，
此前还有 timer_create(222)、alarm(37)。应用输出停在 core begin，没有运行到 Plasma，
所以这次没有取得新的 KWin PF 栈快照。旧串口分拆记录且大量丢失，4651 条 unknown 标记
主要是同一编号循环，不能视为 4651 种缺失 syscall。

现已增加 alarm、rt_sigsuspend，修正 timeout 需要的进程组信号，并限制重复 unknown 输出。
timer_create 仍返回 ENOSYS；此时 timeout 应回退到闹钟，实际来宾回退结果仍需验证。
2026-12-12 已补充真实 XBPS timeout 的宿主故障注入回归，见下文；来宾超时到期行为仍需验证。
新诊断镜像为 `out/kde-plasma-signal-fix/system.img`，不覆盖此前镜像。

新增的独立探针 `tests/linux_signal_wait_probe.c` 先检查信号等待、掩码恢复与 fork/exec
闹钟生命周期，再运行原有 Qt 探针与 Plasma 会话。探针输出前缀为 `[xj380-signal-wait]`；
每阶段都刷新日志。如果等待路径仍有问题，可通过最后一个 phase 定位。
它直接测试信号等待，不依赖尚待验证的 timeout 包装自身。

```sh
clang -std=gnu11 -static -O2 -Wall -Wextra -Werror tests/linux_signal_wait_probe.c -o /tmp/linux-signal-wait-probe
python3 tests/run_kde_qemu.py --artifact-dir out/kde-signal-new --image-only \
    --qt-probe /tmp/linux-qt-probe --signal-probe /tmp/linux-signal-wait-probe
```

账户仍为 kdeprobe/kde123，串口位于新目录的 manual-serial.log。
构建与宿主回归通过不代表 KDE 桌面已经可用，原始 KWin PF 仍待新来宾日志复核。

## Uevent netlink 接收与绑定修正（2026-12-12）

本轮人工日志中的故障与前述 Qt 故障位置不同。对照暂存的
`libkwin.so.6.8.4`，文件偏移 `0x7730b0` 是 `KWin::UdevMonitor::fd() const`
入口的 `mov (%rdi),%rdi`，故障时 RDI=0。栈顶返回地址对应偏移 `0x37be2e`，
即 `GpuManager` 调用该方法后的指令；`Udev::createMonitor()` 在 libudev
监听器创建失败时可以返回空对象。这里不假定用户启动了旧内核。

生产代码回归确认并修正了以下缺口：

- netlink `recvmsg` 按一整个报文接收，再分散到 iovec，保留报文边界，
  支持 PEEK、TRUNC、零容量接收和用户内存复制错误。
- 开启 SO_PASSCRED 时，为本地 provider 的内核来源报文返回 SCM_CREDENTIALS，
  并处理控制缓冲区截断。此前真实 libudev 会丢弃缺少该凭据的事件。
- uevent 绑定遵循显式 `nl_pid`，检测 EADDRINUSE，关闭后释放端口；自动分配避开已占端口。
  接收过程使用已固定的文件对象，不重新查找可能关闭或复用的数值 FD。

实际暂存版 libudev 的创建、过滤器设置、启用和事件解析均通过，且覆盖有/无 udev
控制端点两种情况。此版本在 `/run/udev/control` 不存在时，其 `"udev"` 监听器使用
group 0；测试没有把它伪装为 kernel group，也没有绕过 libudev 的凭据检查。
另覆盖路由 netlink 的 syscall 接收边界、socket 选项、分配失败和所有权回归。
这些测试通过项目 `./ninja` 编译，ASan、UBSan 和泄漏检查通过；
沙箱限制泄漏扫描时需在允许的沙箱外环境执行，而不是关闭泄漏检查。

```sh
python3 -m unittest discover -s tests -p test_uevent_netlink.py -v
python3 -m unittest discover -s tests -p test_rtnetlink.py -v
python3 -m unittest discover -s tests -p test_socket_options.py -v
python3 -m unittest discover -s tests -p test_socket_ownership.py -v
./ninja all -j4
```

宿主回归不证明监听器创建失败的来宾原因已消失，也不证明 KDE 桌面可用。
完整 sendmsg/BPF 过滤执行等兼容性仍不在本轮完成范围内。
QEMU 由用户直接启动，本轮没有自动启动 QEMU。待测镜像为根目录的
`XJ380-kde-netlink.img`，账户 kdeprobe，密码 kde123；串口写到 `serial-kde-netlink.log`：

镜像生成器已读回核验 EFI 分区与 ext4 根分区的内核一致，暂存内核与本轮 Ninja
构建的 SHA-256 均为 `800efe991bf8e15ef6ee118bbbb6fbe6fa22140f6f81299f9173639151b22e77`。

```sh
qemu-system-x86_64 -machine q35 -cpu max -m 4096 -smp 4 \
  -bios OVMF.fd -display gtk -no-reboot -nic none \
  -serial file:serial-kde-netlink.log \
  -drive if=none,id=system,format=raw,file=XJ380-kde-netlink.img,cache=writeback \
  -device ahci,id=ahci -device ide-hd,bus=ahci.0,drive=system,bootindex=0
```

测试产物清理会移除 `out/` 及其中的历史镜像和日志；历史路径不是长期证据存储。
当前待测镜像保留到本次人工测试结束，不删除正在使用的镜像。
本轮原始故障串口另保留为根目录 `serial-kde-netlink-before.log`。

## 每次 Plasma 启动前枚举宿主接口（2026-12-12）

上述 netlink 镜像的人工测试应用日志已另存根目录 `application-kde-netlink.log`。
两次启动都明确报告 `wl_subcompositor isn't supported by the host compositor`，
另有 D-Bus `Error sending credentials: Error sending message: Invalid argument`。
串口中的空错误 `WAYLAND_CLIENT_END` 本身不能证明协议拒绝。
本次只增加启动前诊断，尚未实现子表面协议或修正 D-Bus 凭据发送，不能宣称桌面已修复。

`wayland-utils-1.3.0_1` 通过 XBPS 签名校验后安装进暂存根，没有升级其他包。
每次启动都会打印真实 `wayland-info` 输出及退出码，具体日志标记见前面的启动路径说明。
宿主版和实际暂存 XBPS 版工具均已连接生产 `server.cpp` 完成枚举；
此夹具未提供原生 seat 或 DMA-BUF 导入，只报告核心接口，未伪报 `wl_subcompositor`。
这只是宿主协议对照；随后人工启动取得的来宾接口列表与 `timeout` 回退验证见下文。

镜像生成同时修正了锁定运行库清单遗漏 `/lib64 -> usr/lib` 下解释器路径的问题。
保留 usr-merge 链接，将这些路径纳入内容哈希检查，并拒绝指向其他运行库的链接；
没有更改锁定包、引入新的来宾包管理器或跳过验证。
9 项启动器测试、2 项真实工具测试（ASan/UBSan/泄漏检查）和 28 项运行库回归通过；
所有测试编译均通过项目 `./ninja`，完整 `./ninja all -j4` 通过。

当前待测镜像为根目录 `XJ380-kde-wayland-info.img`，账户仍为 `kdeprobe` / `kde123`。
镜像生成器已校验文件系统及 EFI/根分区内核一致性；内核未修改，SHA-256 仍为
`800efe991bf8e15ef6ee118bbbb6fbe6fa22140f6f81299f9173639151b22e77`。
已从最终磁盘镜像读回核对启动器、XBPS 工具及内核，内容均与本轮源文件或产物一致。
用户直接运行以下命令，不使用 QEMU 启动脚本：

```sh
qemu-system-x86_64 -machine q35 -cpu max -m 4096 -smp 4 \
  -bios OVMF.fd -display gtk -no-reboot -nic none \
  -serial file:serial-kde-wayland-info.log \
  -drive if=none,id=system,format=raw,file=XJ380-kde-wayland-info.img,cache=writeback \
  -device ahci,id=ahci -device ide-hd,bus=ahci.0,drive=system,bootindex=0
```

本次没有启动 QEMU。最终镜像保留供人工测试，`out/` 和不用的镜像在校验完成后清理。

## 本次来宾日志与 syscall 222 核查（2026-12-12）

人工运行 `XJ380-kde-wayland-info.img` 后，已从停止使用的磁盘只读提取应用日志，
另存根目录 `application-kde-wayland-info.log`。没有启动、停止或向 QEMU 注入操作。
日志显示宿主枚举成功（`[xj380-wayland-info] phase=host exit=0`），实际提供：

- `wl_compositor`、`wl_shm`、`xdg_wm_base`、`wl_output`；
- `wl_seat`，具有 pointer/keyboard；
- `wl_data_device_manager`、`zwp_relative_pointer_manager_v1`、`zwp_pointer_constraints_v1`。

没有 `wl_subcompositor`。KWin 随后明确报告
`wl_subcompositor isn't supported by the host compositor` 并退出；
portal 激活也再次报告发送凭据时的 `Invalid argument`。这些阻塞尚未修复。
不能通过伪报接口、吞掉 ancillary data 错误或隐藏 unknown 日志来宣称启动成功。

串口中的 222 是 x86-64 `timer_create`，当前走分派表的默认分支返回 `-ENOSYS`。
同一次启动中 `wayland-info` 和其 `timeout` 包装均退出 0，随后才启动 Plasma；
这证明本次探测没有被 222 卡住，但不验证来宾的超时到期路径。
实际暂存的 XBPS `timeout` ELF 在 `timer_create` 失败后调用 `alarm`，
并将亚秒期限向上取整到秒，故没有为消除日志添加不完整的 POSIX timer 实现。

新增 `tests/test_timeout_fallback.py`：通过项目 `./ninja` 编译一次性 seccomp 夹具，
只在夹具及其后代中强制真实 syscall `timer_create` 返回 `ENOSYS`，
再执行未修改的暂存 XBPS loader/timeout。4 项测试覆盖正常退出码保留、
超时返回 124、忽略 TERM 后升级 KILL，以及 `--preserve-status`；均已通过。
既有生产代码的 alarm/信号回归 2 项也通过（ASan/UBSan/泄漏检查），
其编译已统一改为 `./ninja`。

```sh
python3 -m unittest discover -s tests -p test_timeout_fallback.py -v
python3 -m unittest discover -s tests -p test_signal_wait_alarm.py -v
```

这些仍是宿主用户空间回退测试与生产内核函数回归，不是完整来宾超时或 KDE 成功验证。
本轮没有更改运行时代码、内核或镜像内容，无需重建相同镜像；当前镜像继续保留供后续对照，
只清理本次提取的临时根分区和测试产物。

## KWin 首帧路径诊断（2026-12-20）

为了区分 KWin 是否提交帧、KMS 请求是否成功以及首帧是否真正写入 GOP，
新增了 `wayland-frame-probe`。它连接诊断 KWin，等待 xdg-shell configure，
再提交一张 512×320 的 XRGB SHM 棋盘格，并等待 frame callback。该探针只用于
诊断测试镜像，不改变生产 KDE 启动路径。`frame callback` 表示协议端完成一次帧调度，
不能单独证明画面已经出屏；`display DRM: first scanout` 才表示成功执行首次 scanout。

串口阶段标记的判读：

- `[xj380-frame-probe] connected/configured/committed/frame callback` 分别标出连接、
  初始配置、提交 SHM 缓冲区和收到帧回调的进度。缺失的最后阶段可定位协议路径停顿。
- `[kms-first-frame] mmap ... result=...` 与 `[kms-first-frame] ioctl=... result=...`
  记录首帧附近的缓冲区映射和相关 DRM 请求；`result=0` 表示调用成功，负值为错误码。
- `display DRM: first scanout` 是 KMS 成功接管画面的直接证据。socket ready、KWin 存活、
  或探针收到 frame callback 都不足以替代它。

KWin 完整日志留在来宾 `/var/log/xj380/kwin-drm.*`；测试结束时启动器把与 DRM、
合成器、swapchain、modeset、frame、render device、GBM 和 test buffer 相关的最后 48 行送到串口。
首帧相关 KMS 记录由内核直接写到串口。

首个独立帧探针镜像 `XJ380-kde-drm-frame.img` 已被下一节的 PRIME 修正版替代并清理。
当前镜像路径及 QEMU 命令以“KWin PRIME 缓冲区导出修正”一节为准。

## KWin PRIME 缓冲区导出修正（2026-12-20）

旧版人工运行的完整 KWin 日志曾显示：OpenGL/llvmpipe 初始化成功并枚举出
`Virtual-1`，但输出配置在 GBM 测试缓冲区阶段失败：
`gbm_bo_get_fd_for_plane() failed: Inappropriate ioctl for device`，随后报告
`Preparing test buffer failed`。内核记录的 PRIME 导出请求此前返回 `-ENOTTY`，
当时 KWin 没有进入实际 modeset/scanout。

KMS 现在公布 `DRM_CAP_PRIME` import/export 能力，并实现 Linux x86-64
`PRIME_HANDLE_TO_FD` 和 `PRIME_FD_TO_HANDLE`。导出的 DMA-BUF 文件只允许
`MAP_SHARED` 映射；导入只接受本设备生成的 PRIME 文件。dumb handle、framebuffer、
导出 FD、导入 handle 和映射分别持有共享 backing/页引用，避免任一对象先关闭时
释放仍被其他使用者引用的页面。DMA-BUF sync ioctl 会校验参数；共享 RAM 不需设备缓存维护。
这是让软件 GL/GBM 输出路径前进的兼容层，不表示 VirGL 或硬件加速已接通。

新的独立来宾镜像为仓库根目录 `XJ380-kde-drm-prime.img`，测试账号为
`kdeprobe` / `kde123`。完整 `./ninja all` 和 DRM KMS 回归通过；fbdev
ASan/UBSan/泄漏回归也在沙箱外通过。GPT/ext4 检查通过，根分区内核、图形模块、身份探针、
Wayland 帧探针和启动脚本与构建文件逐字节一致，ESP 内核也已读回核对。
2026-12-20 的来宾串口日志 `serial-kde-drm-prime.log` 已验证 KWin 通过 PRIME/GBM
缓冲区路径并完成首次 scanout，记录为 `display DRM: first scanout pid=42 fb=1`；
测试超时退出时内核记录 `display DRM: native output restored`。Wayland 帧探针记录了
`configured` 和 `committed`，但没有收到 `frame callback`；这不否定 KWin 自己已经 scanout，
两者是不同客户端的观测。KWin 线程仍报告 syscall 149、203 未实现；在这次测试中它们
没有阻止首次 scanout。旧的 `XJ380-kde-drm-frame.img` 和其他过时实验镜像已清理；
`XJ380-kde-drm-identity.img`、`XJ380-kde-drm-test.img` 与 `XJ380-kde-viewport.img`
保留作对照。

用户直接启动（默认 VGA，不添加 `virtio-vga-gl`）：

```sh
qemu-system-x86_64 -machine q35 -cpu max -m 4096 -smp 4 \
  -bios OVMF.fd -display gtk -no-reboot -nic none \
  -serial file:serial-kde-drm-prime.log \
  -drive if=none,id=system,format=raw,file=XJ380-kde-drm-prime.img,cache=writeback \
  -device ahci,id=ahci -device ide-hd,bus=ahci.0,drive=system,bootindex=0
```

验证时依次看 PRIME ioctl、GBM 错误、KWin 自己的 `display DRM: first scanout`，
并结合实际画面检查颜色、稳定性和输入。独立 Wayland 探针的 `frame callback` 只说明
该客户端完成了帧调度；它不是 KWin scanout 的替代证据。

### 完整 Plasma 直接接管试验

使用已准备好的 XBPS root。构建并生成独立镜像，不启动 QEMU：

```sh
./ninja all -j4
IWLWIFI_FIRMWARE=0 python3 -B tests/run_kde_qemu.py --image-only --desktop kde \
  --artifact-dir out/kde-direct-drm-fixed
mv -n out/kde-direct-drm-fixed/system.img XJ380-kde-direct-drm-fixed.img
```

打包前会检查 `graphics.sys` 的必需导入能否在内核模块导出表或 `gpu.sys` 中解析。
Plasma 由内核导出的 `xj380_launch_plasma_session()` 启动，通用进程启动接口不作为模块 ABI。
手动启动沿用上面的 PRIME 测试参数（默认 VGA、GTK，不加 `virtio-vga-gl`），
把镜像改为 `XJ380-kde-direct-drm-fixed.img`，串口改为 `serial-kde-direct-drm-fixed.log`。
测试账号仍为 `kdeprobe` / `kde123`。

串口先确认 `Loaded kernel module: graphics`，登录后再确认
`graphics: KDE direct DRM session ready`、`display DRM: primary master` 和
`display DRM: first scanout`。模块符号和镜像检查不代替来宾启动；首帧也不证明
Plasma 桌面与键鼠已可用。

### Plasma 启动时的低内存回归

修复模块加载后，`serial-kde-direct-drm.log` 记录了 KWin 和 `plasmashell` 启动，
但没有 DRM master 或首帧。物理页耗尽时，`kscreenlocker_greet` 的 ext4 文件映射
继续向未映射地址复制数据，导致内核页故障。文件映射现在会在分配失败时撤销本次建立的
页映射并返回 `ENOMEM`；文件读取失败也会回滚。暂未定位内存耗尽的来源。

已接入 Xwayland 使用的 `setitimer(ITIMER_REAL)`（38），并提供对应的 `getitimer`。
`shmget`（29）、`timer_create`（222）和 `ioprio_set`（251）明确返回 `ENOSYS`，
相关子系统尚未实现；`timeout` 仍可用 `alarm` 回退。

不启动 QEMU 的回归和重新打包命令：

```sh
python3 -B -m unittest discover -s tests -p test_file_mmap_oom.py
python3 -B -m unittest discover -s tests -p test_signal_wait_alarm.py
./ninja all -j4
IWLWIFI_FIRMWARE=0 python3 -B tests/run_kde_qemu.py --image-only --desktop kde \
  --artifact-dir out/kde-direct-drm-oom
mv -n out/kde-direct-drm-oom/system.img XJ380-kde-direct-drm-oom.img
```

沿用默认 VGA 和 GTK 的启动参数，磁盘换成 `XJ380-kde-direct-drm-oom.img`，串口换成
`serial-kde-direct-drm-oom.log`。低内存测试重点是局部映射失败不再导致 WSOD；
KDE 直接出屏仍需独立确认。

### 防止 Plasma 误选嵌套后端

`serial-kde-direct-drm-oom.log` 没有再次记录 WSOD，但也没有 DRM master 或首帧。
该次启动的 `application-24.log` 显示 KWin 因继承 `WAYLAND_DISPLAY` 自动选了 Wayland 嵌套后端。
`KWIN_WAYLAND_BACKEND=drm` 未能更改这一选择。

启动器在宿主探测结束后取消 `WAYLAND_DISPLAY`、`WAYLAND_SOCKET`、`DISPLAY` 和 `XAUTHORITY`，
保留 `XDG_RUNTIME_DIR` 和 `KWIN_DRM_DEVICES=/dev/dri/card0`，让 Plasma 建立自己的显示连接。
探测成功、失败、超时或工具缺失均使用相同的启动环境。

```sh
python3 -B -m unittest discover -s tests -p test_kde_diagnostics.py
./ninja all -j4
IWLWIFI_FIRMWARE=0 python3 -B tests/run_kde_qemu.py --image-only --desktop kde \
  --artifact-dir out/kde-direct-drm-backend
mv -n out/kde-direct-drm-backend/system.img XJ380-kde-direct-drm-backend.img
```

继续使用默认 VGA、GTK，串口输出到 `serial-kde-direct-drm-backend.log`。
应用日志中的 `[xj380-plasma-session] starting without a parent display` 只确认环境已清理；
首帧仍以串口 `display DRM: first scanout` 为准。输入单独验证。

### 直出首帧后的 DPMS 回归

`serial-kde-direct-drm-backend.log` 已出现 `display DRM: first scanout`，但紧接着
`DRM_IOCTL_MODE_OBJ_SETPROPERTY`（`c01864ba`）返回 `ENOTTY`。应用日志显示 KWin
设置连接器 DPMS 为 Off 失败，随后输出配置失败，Qt 回退到占位屏幕。

固定 GOP 卡现在公布并实现 legacy DPMS。灭屏时写入黑帧，保留 DRM master 的显示所有权；
唤醒时恢复当前帧。固件模式不做物理显示器断电。

```sh
python3 -B -m unittest discover -s tests -p test_drm_kms.py
./ninja all -j4
IWLWIFI_FIRMWARE=0 python3 -B tests/run_kde_qemu.py --image-only --desktop kde \
  --artifact-dir out/kde-direct-drm-dpms
mv -n out/kde-direct-drm-dpms/system.img XJ380-kde-direct-drm-dpms.img
```

用上面的默认 VGA、GTK 命令启动 `XJ380-kde-direct-drm-dpms.img`，串口改为
`serial-kde-direct-drm-dpms.log`。检查 `ioctl=c01864ba result=0`，并继续观察
是否有成功翻页（`ioctl=c01864b0 result=0`）及 Plasma 启动画面。ioctl 成功不代表桌面已可用；
键鼠需单独验证。

### 首帧 SETCRTC 与原生输出交接

`serial-kde-direct-drm-dpms.log` 中缓冲区分配和导入成功，但第一次 `SETCRTC`
（`c06864a2`）返回 `EBUSY`，没有 scanout。紧接着成功的 DPMS ioctl
不是首帧成功的证据。

固定 GOP 输出接管时，先阻止新的原生写入，再在自旋锁外限时等待已进入的写入完成。
如果不能等待或等待超时，撤销预留、保留原生写入计数并请求原生重绘。

```sh
python3 -B -m unittest discover -s tests -p test_fbdev_output.py
./ninja all -j4
IWLWIFI_FIRMWARE=0 python3 -B tests/run_kde_qemu.py --image-only --desktop kde \
  --artifact-dir out/kde-direct-drm-handoff
mv -n out/kde-direct-drm-handoff/system.img XJ380-kde-direct-drm-handoff.img
```

继续用默认 VGA、GTK 启动新镜像，将串口写到 `serial-kde-direct-drm-handoff.log`。
先确认 `display DRM: first scanout` 和 `ioctl=c06864a2 result=0`，
再验证后续翻页、实际 Plasma 画面与输入。

### 首帧后的硬件光标清除

`serial-kde-direct-drm-handoff.log` 中首帧与 `SETCRTC` 成功，但紧接着的
`CURSOR2`（`c02464bb`）返回 `ENOTTY`，KWin 拒绝应用输出配置，
Qt 回退到占位屏幕。即使启用软件光标，KWin 的 legacy 路径仍会清除硬件光标。
GOP 后端现在接受 DRM master 对有效 CRTC 发出的清除请求（`handle=0`），
但不支持安装或单独移动硬件光标。

```sh
python3 -B -m unittest discover -s tests -p test_drm_kms.py
./ninja all -j4
IWLWIFI_FIRMWARE=0 python3 -B tests/run_kde_qemu.py --image-only --desktop kde \
  --artifact-dir out/kde-direct-drm-cursor
mv -n out/kde-direct-drm-cursor/system.img XJ380-kde-direct-drm-cursor.img
```

继续使用默认 VGA、GTK，将串口写到 `serial-kde-direct-drm-cursor.log`。
确认首帧后 `ioctl=c02464bb result=0`，再看是否出现成功翻页
（`ioctl=c01864b0 result=0`）和 Plasma 启动画面。

### 直出会话鼠标

KWin 不再继承原生 Wayland 的输入。KDE 镜像为 libinput 提供相对鼠标的
udev 设备描述；内核仅在直出会话提供 `/dev/input/event1`，DRM 取得显示权后才转发
PS/2 和相对 USB 鼠标的移动、按键与滚轮，并且只允许当前登录会话读取。
原生登录流程不变；键盘、绝对坐标设备和 Baloo 标签库不在这次试验范围内。

```sh
python3 -B -m unittest discover -s tests -p test_kde_mouse.py
./ninja all -j4
IWLWIFI_FIRMWARE=0 python3 -B tests/run_kde_qemu.py --image-only --desktop kde \
  --artifact-dir out/kde-direct-drm-mouse
mv -n out/kde-direct-drm-mouse/system.img XJ380-kde-direct-drm-mouse.img
```

用默认 VGA、GTK 启动，不加 USB tablet，串口写到 `serial-kde-direct-drm-mouse.log`。
进入 KDE 后试移动、点击和滚轮；`KDE mouse: event1 opened` 确认设备被打开，
`KDE mouse: first evdev read` 确认客户端读到事件。最终仍以指针和点击可用为准。

旧鼠标镜像已经注册 `event1`，但 KWin 没有打开它。同款 XBPS libudev 的回归复现了
绝对 sysfs 链接导致的枚举失败；改成相对链接后，可以从冷插拔扫描和设备号查询找到鼠标。
当前固定设备用预置 udev 数据冷插拔。`code-cube` 的 `udevadm trigger` 流程另需
`udevd` 和能发出事件的 sysfs 写入接口，不适用于当前镜像的普通文件。

修正后的独立镜像使用同一流程，产物和串口日志名分别改为
`XJ380-kde-direct-drm-mouse-coldplug.img` 和 `serial-kde-direct-drm-mouse-coldplug.log`：

```sh
python3 -B -m unittest discover -s tests -p 'test_kde*.py'
IWLWIFI_FIRMWARE=0 python3 -B tests/run_kde_qemu.py --image-only --desktop kde \
  --artifact-dir out/kde-direct-drm-mouse-coldplug
mv -n out/kde-direct-drm-mouse-coldplug/system.img XJ380-kde-direct-drm-mouse-coldplug.img
```

### KDE final fix: shell, network and Baloo flags

当前修复镜像为 `XJ380-kde-final-fix.img`。staging 会提供
`/bin/bash -> /usr/bin/bash`，ext4 实现 Linux `FS_IOC_GETFLAGS/SETFLAGS` 的兼容边界，
KDE QEMU runner 默认使用 `virtio-net-pci` user networking。手动启动时不要使用
`-nic none`，否则来宾不会枚举网卡；建议沿用已验证的 KVM、VirGL 和 xHCI 组合：

```sh
qemu-system-x86_64 -machine q35 -accel kvm -cpu host -m 8192 -smp 4 \
  -bios OVMF.fd -no-reboot -display sdl,gl=on -vga none \
  -device virtio-vga-gl -device qemu-xhci,id=xhci \
  -device usb-kbd,bus=xhci.0,port=1 -device usb-mouse,bus=xhci.0,port=2 \
  -nic user,model=virtio-net-pci -serial file:serial-kde-final-fix.log \
  -drive if=none,id=system,format=raw,file=XJ380-kde-final-fix.img,cache=writeback \
  -device ahci,id=ahci -device ide-hd,bus=ahci.0,drive=system,bootindex=0
```
