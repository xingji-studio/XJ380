# XJ380(Code Singularity)操作系统

XINGJI 工作室 A 级机密 | 保密编号 XSEC202212011-11-A

## 开发者须知

1. 严禁泄露源代码及非正式版镜像。
2. Push 代码请推送到自己的分支上。
3. 严禁擅自合并分支。
4. 编译环境为 Linux（或 WSL）。请严格按照规定配置开发环境。
5. 更新日志按照 BV1 作为规范（版本+【状态】 日期+用户名），状态分为 已实机测试 \ 已 VM 测试 \ 已虚拟机测试 \ 通过编译未测试 \ 未通过编译未测试 \ 暂未编译（如果实机运行不通过须使用 VMWare 进行测试）

## 快捷键

全局热键、输入法及各原生应用的键盘操作见 [快捷键与键盘操作](docs/KEYBOARD_SHORTCUTS.md)。

## 环境配置

### 环境所用软件

```bash
sudo apt update -y
sudo apt install ninja-build -y
sudo apt install clang -y
sudo apt install g++ -y
sudo apt install gcc-mingw-w64-x86-64 -y
sudo apt install mtools dosfstools -y
sudo apt install qemu-system -y
```

## 编译

```bash
python3 tools/gen_ninja.py --out build.ninja
./ninja -f build.ninja check.tools
./ninja -f build.ninja all
```

根目录存在 `.dontclean` 时，项目正在使用，构建、清理及其他操作会被拒绝。
需要暂停操作时执行 `touch .dontclean`，使用结束后手动 `rm .dontclean`。
统一使用 `./ninja`，以同时保护 `-t clean` 等系统 Ninja 内置操作；保留 `ninja` 写法的
PATH 设置、保护边界及协作约定见 [构建暂停标记说明](docs/BUILD_LOCK.md)。

## 打包磁盘镜像

在 XJ380 桌面运行 [Linux QQ](docs/QQ.md) 时，首次执行 `./ninja qq-fetch` 准备缓存，
再用 `./ninja qq` 启动独立测试盘。QQ 不会写入常规系统盘或安装盘。

要在桌面使用 HMCL 启动 Minecraft 1.20.4 单人游戏，可参照
[HMCL 独立测试盘说明](integration/hmcl/README.md)。该配置仅供本机兼容性测试，默认镜像不包含 HMCL。

要在 XJ380 桌面里用 Linux 版 QEMU 再启动一份 XJ380，见
[嵌套 QEMU 演示盘和自动验收](docs/QEMU.md)。演示盘独立生成，保留现有的 `XJ380.img`。

默认的 ext4 完整系统已集成 [Wine x64](docs/WINE.md)。直接运行 `./ninja installer.iso` 即可生成
带 Wine 的 `XJ380-installer.iso`。`./ninja complete`、`./ninja run-complete` 和 `./ninja vmdk`
也会打包同一套 Wine、Xwayland 和记事本。首次打包会下载缺失的锁定依赖，也可先用
`./ninja wine-fetch` 备好缓存。精简的 `vdisk`、`run` 和全 FAT32 镜像不含 Wine。

`./ninja -f build.ninja vdisk` 默认生成 ext4 系统根分区＋FAT32 EFI 引导分区的 `XJ380.img`。
`complete` 及依赖镜像打包的运行、VMDK 目标采用相同默认值。默认按最终暂存内容的逻辑大小增加
20% 余量，并计入文件系统开销、分区最小容量和 MiB 对齐，自动计算 RAW 镜像容量；
内容减少后重新打包，镜像也会缩小。`VDISK_SIZE_MIB` 可显式指定整盘容量（MiB），
`VDISK_ESP_MIB` 可指定 EFI 分区容量（至少 64 MiB）。显式设置整盘容量时，EFI 分区默认使用 64 MiB；
显式容量不足时打包失败并保留原镜像。
`VDISK_IMAGE` 可指定输出及运行镜像：

```bash
./ninja -f build.ninja vdisk
VDISK_IMAGE=out/XJ380-ext4.img ./ninja -f build.ninja vdisk
VDISK_IMAGE=out/XJ380-ext4.img ./ninja -f build.ninja justrun
# 对已编译的产物直接打包，默认同样使用 ext4＋FAT32：
python3 tools/ninja_build.py vdisk --image out/XJ380-ext4.img
```

原生 Apache-2.0 ext4 驱动已接入普通 VFS，支持日志读写、创建、删除、增长、
截断、重命名及 xattr。需要全 FAT32 镜像时，显式设置 `VDISK_FS=FAT32`：

```bash
VDISK_FS=FAT32 VDISK_IMAGE=out/XJ380-fat32.img ./ninja -f build.ninja vdisk
VDISK_IMAGE=out/XJ380-fat32.img ./ninja -f build.ninja justrun
# 对已编译的产物直接打包：
python3 tools/ninja_build.py vdisk --fs FAT32 --image out/XJ380-fat32.img
```

`VDISK_FS` 在执行打包时读取，大小写不敏感，兼容 `fat32`、`ext4`；非法值会报错。
直接打包的 `--fs` 优先于环境变量。全 FAT32 模式可用 `VDISK_FAT_MIB` 指定 FAT32 分区容量。
ext4 自动模式分别计算系统根分区和 EFI 分区的容量。原生安装器支持全新安装 ext4＋FAT32 双分区。
ext4 镜像通过 GUID、文件系统 UUID 和
内核校验绑定引导分区与系统分区；单独替换其中一份内核会被拒绝启动，应重新打包
完整镜像。支持范围、掉电恢复测试和许可证审查见 [ext4 文档](docs/EXT4.md)。

## 更新版本信息

需要手动更改 ``stage_image_base.sh`` 和 ``build_settings.h`` 。

## 系统配置目录 `/config`

系统根目录规定包含 `/config`，用于集中保存 XJ380 原生组件、服务及应用的系统级配置，
职责类似 Linux 的 `/etc`。新建原生全局配置应按组件划分子目录；用户个人设置、日志和缓存
应存放在各自的目录。`/etc` 继续用于 Linux/POSIX 兼容程序和软件包，已有 `/system/config`
路径保留，现有配置不会自动迁移。

用途、目录分工及维护约定见 [配置目录说明](docs/CONFIG.md)。该文档在构建时同步安装为
系统中的 `/config/README.md`，磁盘镜像、安装器目标系统及安装器临时根文件系统均包含它。
修改后需重新制作对应镜像，例如运行 `./ninja -f build.ninja vdisk`。
