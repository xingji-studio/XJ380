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
探测继承 Plasma 的 `WAYLAND_DISPLAY` 和 `XDG_RUNTIME_DIR`，枚举的是原生宿主，
不是稍后由 KWin 创建的嵌套显示。输出及退出码保存在同次 `application-*.log` 中，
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
