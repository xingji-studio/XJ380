# XJ380(Code Singularity)操作系统

XINGJI 工作室 A 级机密 | 保密编号 XSEC202212011-11-A

## 开发者须知

1. 严禁泄露源代码及非正式版镜像。
2. Push 代码请推送到自己的分支上。
3. 严禁擅自合并分支。
4. 编译环境为 Linux（或 WSL）。请严格按照规定配置开发环境。
5. 更新日志按照 BV1 作为规范（版本+【状态】 日期+用户名），状态分为 已实机测试 \ 已 VM 测试 \ 已虚拟机测试 \ 通过编译未测试 \ 未通过编译未测试 \ 暂未编译（如果实机运行不通过须使用 VMWare 进行测试）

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
ninja -f build.ninja check.tools
ninja -f build.ninja all
```

## 打包磁盘镜像

`ninja -f build.ninja vdisk` 生成 FAT32 系统镜像。`VDISK_SIZE_MIB` 设置整盘容量，默认
3072 MiB；`VDISK_IMAGE` 可指定输出及运行镜像：

```bash
VDISK_IMAGE=out/XJ380-fat32.img ninja -f build.ninja vdisk
VDISK_IMAGE=out/XJ380-fat32.img ninja -f build.ninja justrun
```

当前内核没有可用的 ext4 驱动。`VDISK_FS=ext4` 和 `--fs ext4` 会在修改暂存目录、输出
镜像之前报错。独立宿主打包工具仍保留 ext4 格式测试能力，但不代表系统可以从该分区运行。
新的驱动必须满足闭源主项目与 Apache-2.0 内核的授权要求；接入步骤见
[ext4 接入计划](docs/EXT4.md)。安装器仍使用 FAT32。

## 更新版本信息

需要手动更改 ``stage_image_base.sh`` 和 ``build_settings.h`` 。

## 系统配置目录 `/config`

系统根目录规定包含 `/config`，用于集中保存 XJ380 原生组件、服务及应用的系统级配置，
职责类似 Linux 的 `/etc`。新建原生全局配置应按组件划分子目录；用户个人设置、日志和缓存
应存放在各自的目录。`/etc` 继续用于 Linux/POSIX 兼容程序和软件包，已有 `/system/config`
路径保留，现有配置不会自动迁移。

用途、目录分工及维护约定见 [配置目录说明](docs/CONFIG.md)。该文档在构建时同步安装为
系统中的 `/config/README.md`，磁盘镜像、安装器目标系统及安装器临时根文件系统均包含它。
修改后需重新制作对应镜像，例如运行 `ninja -f build.ninja vdisk`。
