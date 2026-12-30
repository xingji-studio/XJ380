# XJ380 x86_64 双固件安装镜像

`installer.dual.iso` 是独立的安装介质构建目标。同一个 ISO 可通过 UEFI 或传统 BIOS 启动。
`all`、`vdisk`、`installer.iso` 保留原来的构建路径。双引导版使用独立的 EFI 文件、内核和安装器，
共享已有的系统负载、安装会话、分区接口、ext4 写入和登录流程。

## 构建与使用

在包含配套 OpenXJ380 源码的项目根目录构建。需要原有完整安装包的依赖和缓存，以及 NASM、
GNU binutils、xorriso、mtools 和 FAT 工具。以下命令构建发布版并在本地记录文件校验值。

```sh
export XJ380_FINAL_RELEASE_MODE=1
python3 -B tools/gen_ninja.py --out build.ninja
./ninja -f build.ninja -j12 all installer.dual.iso
(cd out/dual && sha256sum XJ380-installer-dual.iso > XJ380-installer-dual.iso.sha256)
(cd out/dual && sha256sum -c XJ380-installer-dual.iso.sha256)
```

将 `out/dual/XJ380-installer-dual.iso` 挂到虚拟光驱，或用写盘软件的 **DD／原始镜像模式**
写入专用 U 盘。写盘会覆盖 U 盘上的内容。解压、文件复制和重新制作 ISO 会改变 BIOS 引导所用的扇区地址。
校验值只用于检查文件是否一致。当前引导程序需要固件允许加载本项目的 EFI 文件。

**先备份。安装会清空所选分区，双引导还会修改该盘的主引导代码和分区表。**
请按容量、位置和分区号核对目标盘。没有可恢复的断电回滚，也不提供无损缩容或原地升级。

1. 在固件启动菜单中选中安装介质的 UEFI 或 BIOS 入口。进入分区列表后，使用鼠标或上下键选择目标分区或空闲区域。
2. 如果以 UEFI 启动并选中 GPT 或空盘，需要两种固件都能启动安装后的系统时，**选择目标后按 F4** 或点
   `BIOS + UEFI (F4)`。切换目标或刷新后，请重新核对启动方式。
3. 按 Enter 进入确认页。检查磁盘、分区和 `BIOS + UEFI` 提示后，按 F8 执行。分区工具里的 F8 只执行当前选中的操作。
4. 安装成功后按 F12 关机，移除安装介质，从目标硬盘启动。首次启动应进入创建管理员账号的登录界面。

| 启动安装器的方式 | 目标盘 | 安装行为 |
| --- | --- | --- |
| BIOS | 已有 MBR 或 GPT | 保留分区表类型，自动选择双引导 |
| BIOS | 空盘 | 容量不超过 2 TiB 时新建 MBR，超过时新建 GPT，自动选择双引导 |
| UEFI | 已有可编辑 MBR | 保留 MBR，自动选择双引导 |
| UEFI | 已有 GPT 或空盘 | 默认沿用 UEFI 安装，空盘新建 GPT。F4 可选择双引导 |

通过 UEFI 安装时会按当前分区表类型登记 XJ380 启动项。通过 BIOS 安装时无法写入 UEFI 固件变量。
两种方式新建的双引导分区都提供 `\EFI\BOOT\BOOTX64.EFI` 和 `\EFI\XJ380\BOOTX64.EFI`。
切换到 UEFI 时，若固件没有自动查找该磁盘上的 EFI 文件，可在固件菜单中直接选择上述文件。
部分固件限制 MBR 磁盘上的 UEFI 启动，或只扫描第一个 ESP。

## 分区工具及保护范围

- F2 切换语言，F5 刷新，F3 新建分区，Delete 删除，F6 进入格式化并可继续切换文件系统，Esc 返回。
  支持 ext4、FAT32、exFAT 和 NTFS 格式化，实际选择受分区类型、容量和内置格式化器限制。系统根分区使用 ext4。
- 支持 512 字节逻辑扇区的常规 MBR 主分区，单盘最多 4 个表项，磁盘容量上限为 2 TiB。
  扩展分区或 EBR、动态磁盘、混合或残缺的保护 MBR、重叠或越界的表项不会进入 MBR 编辑路径。
  没有可用写入和刷新保证的设备不能成为安装目标。
- 双引导需要在同一个选中区域新建一个 100 MiB 的 EFI 系统分区。选择已有数据分区需要额外 1 个空表项，
  选择空闲空间需要 2 个空表项。布局会将旧式 MBR 起始扇区向内对齐到 1 MiB，末端向内对齐到 4 KiB。
  测试使用 4 GiB 虚拟盘，实际可安装容量由系统包和文件系统预检决定。
- 新 ESP 的前 99 MiB 是 FAT32，末尾 1 MiB 为 BIOS 第二阶段保留区。其余空间为 ext4 根分区。
  双引导不复用已有 ESP，不占用分区前间隙，也不跨盘放置启动文件。请勿扩展 FAT 卷至 ESP 末尾。
- 双引导只接受空白主引导代码或通过当前版本结构和代码检查的 XJ380 启动代码。其他引导程序会阻止该操作，
  请勿手动清除扇区来绕过检查。安装器校验分区表快照以及启动文件和第二阶段的写入结果，
  最后发布 LBA 0 的前 440 字节。保留已有非零 MBR 磁盘签名，缺失时补充签名。
- MBR 根分区使用 96 字节 `root.bin` 的第 3 版，记录磁盘签名、分区号、起始扇区、长度、类型、ext4 UUID 和内核校验值。
  同一签名出现多次或标识不符时拒绝挂载，避免从错误的磁盘启动。GPT 绑定继续使用原格式。
- BIOS 安装器按镜像标识和文件位置识别源介质。请只连接一份安装介质。使用 USB 安装时，
  保留源盘保护机制，建议安装到内部硬盘。

## 硬件前提与验证

BIOS 路径需要 x86_64、EDD 扩展读盘、E820、ACPI 的 APIC 和 HPET，以及 32 位线性 VBE 显示模式
（1280×720、1024×768 或 800×600）。当前 BIOS 内存映射向内核提供低 64 GiB 内的可用 RAM。
固件必须能够读取启动盘，内核还需要对应的存储驱动。旧主板若没有 NVMe 启动支持，即使安装器可以使用
NVMe，BIOS 也可能无法从该硬盘启动。虚拟机测试使用 3 GiB RAM。实机、特定固件的
Secure Boot 策略及超出上述范围的控制器需要独立验证。

以下回归使用 QEMU TCG、SeaBIOS、项目内的 OVMF.fd 和临时虚拟磁盘。需要 qemu-img、sfdisk、sgdisk、
mtools、xorriso、e2fsprogs、dosfstools，主机测试还使用 Clang 和 sanitizers。每个虚拟机测试单独运行，
临时目录要有足够空间容纳稀疏文件。测试只为新建的临时磁盘提供写入权限。

```sh
python3 -B tests/test_dual_boot.py
python3 -B tests/run_dual_boot_qemu.py --release --firmware bios --scheme mbr --fsck --desktop --legacy-cpu
python3 -B tests/run_dual_boot_qemu.py --release --firmware bios --scheme mbr --bus ide --no-1g --fsck
python3 -B tests/run_dual_boot_qemu.py --release --firmware bios --scheme gpt --bus nvme --fsck
python3 -B tests/run_dual_boot_qemu.py --release --firmware uefi --scheme gpt --fsck
python3 -B tests/run_dual_boot_qemu.py --release --firmware bios --scheme blank --transport usb
python3 -B tests/run_dual_boot_qemu.py --release --firmware uefi --scheme mbr --transport usb --usb-mib 8192 --second-disk
python3 -B tests/run_dual_boot_qemu.py --release --firmware uefi --scheme gpt --native
python3 -B tests/run_dual_boot_qemu.py --release --scheme mbr --tools
```

除了空盘场景，安装测试选择第 3 分区，并校验磁盘标识、第 1 分区表项，以及选区外不含分区表的全部扇区。
USB 测试还会将虚拟 U 盘与原始 ISO 逐字节比较。可加 `--usb-mib 8192` 模拟写入容量大于镜像的 8 GiB U 盘。
`--fsck` 在安装完成关机后复制分区并进行只读检查。双引导测试移除 ISO，分别用两种固件从同一块
已安装硬盘的独立临时覆盖层冷启动。`--native` 验证未按 F4 的 UEFI 默认路径。
`--tools` 验证 MBR 格式化、删除和重新创建。`--desktop` 在断网的虚拟机覆盖层内创建临时账号，
打开桌面菜单并启动终端执行 `pwd`。这些测试不会在 ISO 中预置账号或密码。
`--second-disk` 选择第二块可写盘，并比对第一块盘在安装前后的整盘 SHA-256。用 `--bus` 可选择 ahci、ide 或 nvme。
本机 Q35 默认将 NVMe 映射到 4 GiB 以上，SeaBIOS 1.17 在读取引导扇区前就报无启动盘。测试脚本在 BIOS
的 NVMe 场景中为安装和冷启动都传入 `-fw_cfg name=opt/org.seabios/pci64,string=0`，让固件能访问控制器。
`--legacy-cpu` 使用 qemu64，关闭 RDSEED、RDRAND 和 virtio-rng，可配合 `--desktop` 验证旧处理器上的首次登录。
`--no-1g` 可关闭 CPU 的 1 GiB 大页功能。TCG 模拟 IDE 的
PIO 传输较慢，请预留更长的时间。结果、屏幕截图和日志保存在 `out/dual/tests/`，
通过的运行会生成记录参数与镜像 SHA-256 的 `pass.json`。

带调试串口的构建请去掉 `--release`。在调试版的 MBR 安装测试中可追加 `--check-identity`
验证其他磁盘排在目标盘之前、重复签名拒绝启动两种情况。
