# 在 XJ380 桌面运行 Linux QQ

独立测试盘使用[腾讯发布的 Linux QQ](https://im.qq.com/linuxqq/index.shtml) 3.2.36-55173（amd64）。
QQ 在 XJ380 的 Linux 兼容层中运行。普通系统盘、安装盘和发布镜像保持原样。

## 启动

在已准备好子模块和常规编译环境的仓库根目录执行以下命令。打包需要
`dpkg-deb`、`zstd`、`sgdisk`、`mtools`、`dosfstools`、`e2fsprogs` 和 GTK 3 开发头文件
（Debian/Ubuntu 上的 `libgtk-3-dev` 和 `pkg-config`），运行需要 QEMU 和 OVMF。

```sh
python3 tools/gen_ninja.py --out build.ninja
./ninja qq-fetch
./ninja qq -j8
```

`qq-fetch` 下载并校验缺少的安装包和运行库。缓存已备齐时可直接执行 `./ninja qq -j8`。
只打包可运行 `./ninja qq-image -j8`。默认镜像为 `out/qq/XJ380-qq.img`，新盘的 ext4 根分区为 2 GiB。
在 WSL 中将镜像放在 Linux 文件系统上可减少跨文件系统读取的开销。例如在首次打包前设定路径，
后续也使用同一路径启动。

```sh
QQ_IMAGE="$HOME/.local/share/xj380/qq-XSK2.1-new.img" ./ninja qq -j8
```

1. 首次启动时在 XJ380 内创建用户并登录，双击桌面的 **QQ**。也可在文件管理器打开 `/apps/QQ.desktop`。
2. 如收到文件访问提示，确认申请方为 `linux-gui`、路径为 `/apps/QQ.desktop` 后允许读取。
3. 等待扫码登录页，也可点击下方的“账号登录”。使用者自行决定是否登录。建议用测试账号验证。
4. 在搜索框或聊天编辑框中，单按 Shift 切换中英文。输入 `nihao` 后，用空格或数字选词。
   可在发送前清空草稿。旧盘不包含新增的 [GTK 输入法模块](INPUT_METHOD.md#linux-图形程序)，
   首次使用此版本请指定一个新的 `QQ_IMAGE` 路径。

系统默认给虚拟机分配 4 个虚拟 CPU、7168 MiB 内存，优先使用 KVM，无法使用时回退到 TCG。
`QQ_NETWORK=user` 使用 e1000 和 QEMU 用户网络，无主机端口转发。可用 `QQ_NETWORK=none ./ninja qq`
检查断网提示。可选变量还有 `QQ_ACCEL=auto|kvm|tcg`、`QQ_CPUS`、`QQ_MEMORY_MIB`、`QQ_DISPLAY` 和 `QQ_QEMU`。

同一构建会复用已有盘，用户配置保存在来宾的个人目录中。镜像旁的 `.qq.json` 记录打包输入和关键组件哈希。
如组件已经变化或旧盘缺少匹配记录，使用新路径，例如 `QQ_IMAGE=out/qq/second.img ./ninja qq`。
请在清理 `out/` 前备份需要保留的镜像和记录。禁止将独立盘指向根目录的 `XJ380.img`。

## 兼容性与验证范围

- `linux-gui.elf` 启动原包的 `/opt/QQ/qq`。桌面入口使用 `--ozone-platform=x11`，经 Xwayland
  显示在 XJ380 桌面上，保留软件渲染和 Electron 默认沙箱设置。直接使用 Wayland 时曾复现首次启动无窗。
- 该程序最后一个 `PT_LOAD` 的相对地址为 `0x43da3000`。Linux ELF 加载器按段映射实际使用的页面，
  按页合并重叠权限，留出中间空隙，使解释器可映射到 `0x60000000`。每个映像的实际映射仍限 1 GiB。
  `fork` 共享只读代码和常量页，可写数据保持私有。若 `mprotect` 申请写权限，先分离对应的共享页。
  这能降低登录后 Chromium 创建聊天窗口渲染进程时的内存峰值。
- `tools/qq_runtime.lock.json` 固定原包及三项额外动态库的来源和 SHA-256。只提取包文件，不执行安装脚本。
  QQ 和图标留在本机缓存、测试盘内。镜像中可查看 `/system/licenses/qq-acceptance/MANIFEST.json`、
  各库的版权文件及 `/opt/QQ/LICENSE*`。此集成仅供本地兼容性验证。
- 自动回归验证扫码页与账号登录页，登录后的聊天列表需使用者扫码确认。语音和直播插件仍缺 PulseAudio、
  OpenGL 等依赖。虚拟机的本地账户、登录信息和缓存会随镜像保留，请妥善保管。

## 回归测试

使用未登录过的独立镜像。以下测试在每轮的新副本中设置临时系统用户，只双击一次桌面快捷方式。
联网模式检查扫码图案是否加载，随后切换到账号登录页，不输入 QQ 账号或密码。每次运行应选择新的输出目录。

```sh
PYTHONPATH=.:tests python3 -m unittest test_qq_runtime test_qq_qemu test_elf_loader test_epf_pages test_page_directory_lifetime
export QQ_IMAGE=out/qq/clean-test.img
./ninja qq-image -j8
python3 tests/run_qq_qemu.py --output out/qq/test-offline
python3 tests/run_qq_qemu.py --online --runs 5 --output out/qq/test-online
```

`result.json` 记录各轮从双击到首次识别登录面板、显示扫码图案、切换到稳定账号页的耗时和失败原因。
任何一轮超时、物理页分配失败或 QQ 进程异常都会使测试返回非零。串口中若出现 `[frame-failure]`
并且 `free=0/0/0`，表示来宾已耗尽可分配物理页，可能导致新渲染进程创建失败和白窗。
启动诊断可查看各轮的 `serial.log`、`qq-account.png` 或 `qq-offline.png`。手动启动时，
串口日志位于镜像旁，应用输出位于来宾个人目录的 `.xj380-linux-gui/application-<PID>.log`。

以下可选联网测试在未登录镜像的临时副本上启动真实 QQ，切换至空白账号框后，
分别用空格和数字 1 选词，核对“你好”和“你好你好”的字形。测试不会提交登录。
字形校验使用当前版本在 1280×768 桌面上的固定布局，升级客户端或字体时需重新核对。

```sh
python3 tests/run_linux_ime_qemu.py --backend=qq-online --output out/qq/test-ime-qq
```
