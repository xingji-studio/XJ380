# XJ380 持久化 U 盘系统

`./ninja -f build.ninja usb.img` 生成 `XJ380-USB.img`，用于将完整系统直接写入 U 盘。
启动后进入正常首次账号创建或登录、桌面与应用，不运行安装程序。账号、设置和串口日志
保存在 U 盘上，后续启动继续使用。默认镜像 4096 MiB，使用至少 8 GB 的 U 盘。

## 布局与启动

镜像使用 GPT 和双 FAT32：Windows 可见的普通数据分区 `XJ380USB` 保存系统与用户数据，
独立的 64 MiB ESP `XJ380EFI` 保存默认 UEFI 引导入口、内核及根分区绑定描述符。
数据分区不提供另一个默认 EFI 入口。引导绑定使用已有的 FAT32 version-2 格式，将磁盘
GUID、两分区 GUID、FAT 卷序列号和内核校验绑定，避免启动 U 盘后误用内置 XJ380 根分区。

烧录到较大的 U 盘后，分区仍保持镜像内的固定容量，额外空间不自动分配。内核仅在主 GPT
及原镜像末尾的备份 GPT、分区表完整一致时接受该布局；校验失败仍拒绝绑定根启动。
此过程不搬移 GPT、不扩容文件系统，也不修改磁盘元数据。

FAT32 适合从 Windows 直接读取日志，单个文件须小于 4 GiB。它沿用现有 FAT 镜像的链接
实体化规则，不能提供 ext4 的 Unix 链接、权限和稀疏文件语义。镜像包含正常系统与桌面应用，
可选的大型 JDK、Node、Minecraft 等运行库仍由对应 `IMAGE_*` 构建选项决定。

USB mass-storage 的 `IOBLKSYNC` 通过 SCSI `SYNCHRONIZE CACHE (10)` 等待介质完成刷新，
与读写共用设备传输锁并保持热拔出引用。传输错误返回文件系统；安装源与硬件只读保护
仍禁止写入。命令的 IMMED、LBA 和块数均为零，语义参见
[T10 SBC-3](https://t10.org/ftp/t10/document.05/05-344r0.pdf)。不支持缓存刷新或传输失败的
设备会报告日志/文件写入错误，不把空 ioctl 返回值当作成功。

## 生成

```sh
IMAGE_TOOLCHAIN=none USB_SIZE_MIB=4096 ./ninja -f build.ninja usb.img -j4
```

`IMAGE_TOOLCHAIN=none` 使用已准备的发行版运行库，避免将较新宿主工具链库混入锁定的
运行环境。首次准备依赖沿用项目现有 `prepare` 流程。`USB_IMAGE` 可指定其他输出文件，
`USB_ESP_MIB` 默认 64，`USB_WORK_DIR` 默认 `/var/tmp`。完整暂存树与分区中间文件在成功
或失败后都会清理，只保留完成的镜像，失败不会替换已有镜像。

它复用 `vdisk` 的系统暂存及现有 FAT 镜像生成器，再生成独立 ESP 和启动绑定。
`tools/make_usb_image.py` 只接受普通文件输出，不选择或写入宿主物理磁盘。

## 使用与取日志

1. 用支持原始磁盘镜像的烧录工具，以原始镜像/DD 模式将 `.img` 写入整个 U 盘。
   此操作会覆盖该 U 盘原有分区和数据；不要将镜像作为普通文件复制进 U 盘。
2. 在笔记本启动菜单选择该 U 盘的 UEFI 入口。首次创建自己的账号，之后直接登录使用。
3. 复现全屏刷新、窗口移动等问题；需要时运行正常系统里的图形性能测试程序。
4. 从 XJ380 正常关机，再拔下 U 盘插回 Windows。打开 `XJ380USB` 数据卷，取出：
   - `var\log\xj380\serial-current.log`
   - `var\log\xj380\serial-previous.log`

日志会保留启动前期 GPU 初始化信息，并在下次启动时轮换。取日志前不要多次重启。
日志保存与容量限制详见 [串口日志](SERIAL_LOGGING.md)。旧安装镜像继续保留，U 盘镜像
作为独立文件交付。

## 验证范围

镜像生成后应核对两分区类型、绑定描述符、FAT 卷序列号、内核和图形模块的实际读回。
运行验证须通过真实 QEMU USB mass-storage 启动正常登录和桌面，并用更大容量的 USB
克隆、并存内置磁盘测试根选择；检查重启后用户数据和两轮日志的持久化。
QEMU 不提供 Intel 6300U 的真实 GPU，USB 启动通过不等于显卡性能验收通过。

`tests/run_usb_desktop_qemu.py --image XJ380-USB.img --binaries out --artifact-dir /var/tmp/usb-check`
使用独立 pflash NVRAM、8 GiB 一次性 USB 克隆和可写的内置干扰盘，连续两次通过正常界面
创建账号/登录、打开文件管理器，再从 FAT 卷取回日志并比较上一轮内容。测试使用正常产品
内核，结束方式是日志写入后 QMP 退出，不声称验证了正常关机或断电恢复。测试前可用
`--firmware-code` 和 `--firmware-vars` 指定匹配的一组 OVMF code/vars 模板。
