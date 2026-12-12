# 在 XJ380 桌面运行 HMCL

这是本机 KVM 测试用的可选配置。文件管理器通过 Linux GUI 启动原版 HMCL 3.17.3。
启动器使用 JavaFX 21.0.8、GTK 3 和 Xwayland，Minecraft 1.20.4 使用 Java 17、
Wayland 和 VirGL。两个窗口都由 XJ380 桌面管理。默认系统镜像及原有的 Minecraft 和 Demo 入口保持原样。

## 启动已有镜像

需要可读写的 `/dev/kvm`，支持 SDL、OpenGL 及 `virtio-vga-gl` 的 QEMU 和可用的宿主图形会话。
从仓库根目录运行以下命令。镜像以可写方式启动。要保留首次开机状态，先复制一份镜像再运行。
`./ninja clean` 会移除 `out/`。长期游玩请把磁盘副本放到构建目录外，使用该副本的路径。

```bash
python3 tools/hmcl_image.py run --image out/hmcl/XJ380-HMCL-1.20.4.img
```

此命令使用 4 个 vCPU、4608 MiB 内存和一块 VirtIO GPU，禁用来宾网卡。
在 WSLg 上测试使用 SDL 的 X11 后端和 D3D12。多 GPU 主机可在运行前执行
`export MESA_D3D12_DEFAULT_ADAPTER_NAME=NVIDIA` 选择对应显卡。宿主音频由项目自动探测。
没有播放设备时可设置 `AUDIO_BACKEND=none` 静音启动。

1. 进入 XJ380，首次开机按界面创建系统用户。打开文件管理器的“应用”，双击 `hmcl.desktop`，按提示处理系统授权。
2. 阅读 HMCL 首次启动协议，自行决定是否接受。启动器可能提示软件渲染，点击“确定”即可。游戏有独立的渲染路径。
3. 点击“没有游戏账户”，选择“离线模式”，输入本地玩家名并点击“登录”。返回首页，确认选中 1.20.4 后点击“启动游戏”。
4. 初次出现辅助功能页时点击“继续”，再选“单人游戏”创建世界。下次使用同一系统用户和离线账号打开存档。
5. 退出时先在游戏里“保存并退回到标题屏幕”，等主菜单出现再退出游戏。HMCL 会重新显示，关闭启动器后从系统菜单关机。
   生成和保存世界可能需要几分钟，请等写入完成。开发版可按 Ctrl+Alt+L 隐藏串口叠加层。

## 从源码制作本地测试盘

在 Linux 文件系统上按[项目构建说明](../../README.md)准备子模块和工具链，另需 Python 3、GNU tar、zstd、e2fsprogs 以及项目制盘工具。
首次准备依赖需要宿主联网。使用新输出路径，已有镜像和存档不会被替换。

```bash
python3 tools/gen_ninja.py --out build.ninja
./ninja -f build.ninja all -j6
python3 tools/hmcl_image.py fetch
python3 tools/hmcl_image.py build --image out/hmcl/XJ380-HMCL-1.20.4.img
python3 -B -m unittest discover -s tests -p 'test_hmcl_image.py'
```

`fetch` 沿用现有 Java、Minecraft、X11、Mesa 和终端运行包的锁。新增输入见
[runtime.lock.json](runtime.lock.json)，缓存在 `Bf/hmcl-cache/`。
GTK 复用 [Linux 图形依赖锁](../../tools/vscode_graphics_runtime.lock.json) 和 `out/vscode/cache/{runtime,review}/`。
`build` 只读取本地依赖，校验 3,845 个客户端原始文件、启动器、JavaFX 和动态库，生成 3400 MiB 的 ext4 系统盘。
HMCL 和 OpenJFX 作为独立用户态程序使用，许可材料位于来宾 `/system/licenses/hmcl/`。
原版游戏适用其[原有使用条件](../../resources/minecraft-client17/SOURCE.md)，离线账号只提供本地玩家身份。
不随仓库发布第三方二进制、游戏资产、个人数据或磁盘镜像。

## 数据与限制

- 首次启动在 `$HOME/.local/share/xj380-hmcl` 下创建工作区。账号和界面偏好由 HMCL 自行保存。镜像没有预置账号、凭据、协议同意记录或存档。
- 游戏目录在工作区的 `.minecraft`，世界在 `.minecraft/saves/`。客户端、版本元数据、库和资源链接到 `/usr/share/minecraft-client/1.20.4`。此配置仅验证了预装的 1.20.4。升级、安装其他版本和修复下载不在本次范围内。
- 仅预装实例使用 `notCheckGame`，避免将制盘时已校验的数千个资源再次复制进用户缓存。损坏时请备份存档并用校验通过的输入重建。HMCL 通过命令包装器调用系统 Java 17，保留它提供的玩家和游戏参数。
- 新工作区默认中文、快速画质、视距 6、模拟距离 5、关闭垂直同步。可在游戏内调整，重新打开启动器会保留修改。
- 断网时更新、Realms 和在线服务可能记录网络错误。系统缺少 Flite，游戏复述功能不可用。测试中 OpenAL 能播放音效，但 HDA 偶尔失步，可能短暂断音后重连。

## 本机验收

[2026 年 12 月 12 日记录](acceptance-20261212.json)覆盖断网新建生存世界、移动和跳跃、存档关机、冷启动读档和再次正常退出。
重启后离线账号、玩家身份和读档位置均与上次保存一致。两次关机后对根分区副本运行 `e2fsck -fn`，均返回 0。
两次保存分别用时 124 秒和 219 秒。游戏窗口累计 12,844 帧均经 VirGL 呈现，包含菜单帧，未测稳定游玩帧率。
两次录音分别匹配到 2 次和 1 次原版按钮音效，复测未达到 2 次匹配的门槛。仍有画面停顿和间歇性断音。
