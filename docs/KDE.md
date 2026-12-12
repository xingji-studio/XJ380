# KDE Plasma 桌面

KDE 是通过 XBPS 安装的独立 Linux 用户空间桌面。原生登录继续负责账户认证；
登录后默认通过 linux-gui 启动 Plasma。KWin 使用已有原生 Wayland 连接进行嵌套合成。
软件包中的 GPL/LGPL 组件作为独立用户空间程序及其库运行，没有引入内核或专有应用链接。

## 准备和选择

在仓库根目录执行：

```sh
./ninja prepare
./ninja all -j4
./ninja vdisk
```

prepare 的默认 IMAGE_KDE=1 会安装 `resources/desktop/plasma-packages.txt`，
包括 kde-plasma、Konsole、Dolphin、D-Bus、Mesa、Qt Wayland 和字体。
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
启动独立会话总线后执行 startplasma-wayland。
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
新诊断镜像为 `out/kde-plasma-signal-fix/system.img`，不覆盖此前镜像。

新增的独立探针 `tests/linux_signal_wait_probe.c` 先检查信号等待、掩码恢复与 fork/exec
闹钟生命周期，再运行原有 Qt 探针与 Plasma 会话。探针输出前缀为 `[xj380-signal-wait]`；
每阶段都刷新日志。如果等待路径仍有问题，可通过最后一个 phase 定位。
它直接测试信号等待，不依赖尚待验证的 timeout 包装自身。

```sh
clang -std=gnu11 -static -O2 -Wall -Wextra -Werror tests/linux_signal_wait_probe.c -o /tmp/linux-signal-wait-probe
python3 tests/run_kde_qemu.py --artifact-dir out/kde-signal-new --image-only \
    --qt-probe /tmp/linux-qt-probe --signal-probe /tmp/linux-signal-wait-probe
sh out/kde-plasma-signal-fix/run-manual.sh
```

账户仍为 kdeprobe/kde123，串口位于新目录的 manual-serial.log。
构建与宿主回归通过不代表 KDE 桌面已经可用，原始 KWin PF 仍待新来宾日志复核。
