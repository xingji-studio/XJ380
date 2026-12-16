# 在 XJ380 桌面运行 Linux QQ

独立测试盘使用[腾讯发布的 Linux QQ](https://im.qq.com/linuxqq/index.shtml) 3.2.36-55173（amd64）。
QQ 在 XJ380 的 Linux 兼容层中运行。普通系统盘、安装盘和发布镜像保持原样。

## 启动

在已准备好子模块和常规编译环境的仓库根目录执行以下命令。打包需要
`dpkg-deb`、`zstd`、`sgdisk`、`mtools`、`dosfstools` 和 `e2fsprogs`，运行需要 QEMU 和 OVMF。

```sh
python3 tools/gen_ninja.py --out build.ninja
./ninja qq-fetch
./ninja qq -j8
```

`qq-fetch` 下载并校验缺少的安装包和运行库。缓存已备齐时可直接执行 `./ninja qq -j8`。
只打包可运行 `./ninja qq-image -j8`。默认镜像为 `out/qq/XJ380-qq.img`。

1. 首次启动时在 XJ380 内创建用户并登录，双击桌面的 **QQ**。也可在文件管理器打开 `/apps/QQ.desktop`。
2. 如收到文件访问提示，确认申请方为 `linux-gui`、路径为 `/apps/QQ.desktop` 后允许读取。
3. 等待扫码登录页，也可点击下方的“账号登录”。使用者自行决定是否登录。建议用测试账号验证。

系统默认给虚拟机分配 4 个虚拟 CPU、7168 MiB 内存，优先使用 KVM，无法使用时回退到 TCG。
`QQ_NETWORK=user` 使用 e1000 和 QEMU 用户网络，无主机端口转发。可用 `QQ_NETWORK=none ./ninja qq`
检查断网提示。可选变量还有 `QQ_ACCEL=auto|kvm|tcg`、`QQ_CPUS`、`QQ_MEMORY_MIB`、`QQ_DISPLAY` 和 `QQ_QEMU`。

同一构建会复用已有盘，用户配置保存在来宾的个人目录中。镜像旁的 `.qq.json` 记录打包输入和关键组件哈希。
如组件已经变化或旧盘缺少匹配记录，使用新路径，例如 `QQ_IMAGE=out/qq/second.img ./ninja qq`。
请在清理 `out/` 前备份需要保留的镜像和记录。禁止将独立盘指向根目录的 `XJ380.img`。

## 兼容性与验证范围

- `linux-gui.elf` 启动原包的 `/opt/QQ/qq`。桌面入口选择 Wayland、软件渲染和临时文件共享内存，
  保留 Electron 默认沙箱设置。图形运行库与 Firefox 共用，另提供 Xwayland 给依赖 X11 的组件。
- 该程序最后一个 `PT_LOAD` 的相对地址为 `0x43da3000`。Linux ELF 加载器按段映射实际使用的页面，
  合并相邻和重叠的页区间，留出中间空隙，使解释器可映射到 `0x60000000`。每个映像的实际映射仍限 1 GiB。
- `tools/qq_runtime.lock.json` 固定原包及三项额外动态库的来源和 SHA-256。只提取包文件，不执行安装脚本。
  QQ 和图标留在本机缓存、测试盘内。镜像中可查看 `/system/licenses/qq-acceptance/MANIFEST.json`、
  各库的版权文件及 `/opt/QQ/LICENSE*`。此集成仅供本地兼容性验证。
- 已在四核 KVM 验证中文断网提示、联网显示扫码页和鼠标切换账号登录页。一次并行构建期间的诊断启动未显示窗口，
  原因尚未确认。未验证账号登录、收发消息和文件传输。语音和直播插件仍缺 PulseAudio、OpenGL 等依赖。

## 回归测试

以下测试在镜像副本中设置临时系统用户，通过真实桌面快捷方式启动 QQ。联网模式检查扫码图案是否加载，
随后切换到账号登录页，不输入 QQ 账号或密码。每次运行应选择新的输出目录。

```sh
PYTHONPATH=.:tests python3 -m unittest test_qq_runtime test_elf_loader test_native_rtld test_firefox_runtime
python3 tests/run_qq_qemu.py --output out/qq/test-offline
python3 tests/run_qq_qemu.py --online --output out/qq/test-online
```

启动诊断可查看测试输出中的 `serial.log`、`qq-account.png` 或 `qq-offline.png`。手动启动时，
串口日志位于镜像旁，应用输出位于来宾个人目录的 `.xj380-linux-gui/application-<PID>.log`。
