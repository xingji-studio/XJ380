# XJ380 增量更新包

`.xup` 文件用于把一个已安装的 XJ380 基座版本升级到更高的系统版本。联网发布的更新包采用累计包语义，生成器选择的基座镜像代表该包的最低支持版本。发布流程必须使用固定的最低支持镜像生成累计包，不能把普通中间版本差异包当作可跨版本安装包。

## 文件格式

文件由固定的 24 字节文件头和一个原始 7z 数据流组成。

```text
offset  size  meaning
0       4     ASCII `7XUP`
4       4     little-endian uint32_t，目标版本发布日期，格式为 YYYYMMDD，保留旧字段
8       4     uint32_t `x3_major`
12      4     uint32_t `x3_minor`
16      4     uint32_t `x3_mday`，格式为 YYMM
20      4     uint32_t `patch`，对应版本号中的 `-VV`
24      ...   7z 更新包
```

更新器读取 `/config/system/system-info.json` 中的 `system_version`，按 `(x3_major, x3_minor, x3_mday, patch)` 依次比较。前半部分 `X.X.YYMM` 更高时直接允许升级，前半部分相同则比较 `patch`。因此读取包头即可完成向下升级检查，无需先解压 7z 数据。旧的 8 字节包头只在旧版 `X.X.0` 系统上按发布日期字段读取，已经使用新版本号的系统会拒绝旧格式包头。

基座系统仍可以使用旧的 `1.0.0` 版本字符串。首发版本曾使用 `X.X.0-YYYYMMDD` 形式，检查器会把日期后缀按旧版发布日期处理，并允许后续 `X.X.YYMM-VV` 版本升级。生成器要求目标镜像使用新的 `X.X.YYMM-VV` 格式。

7z 包内的路径都是相对于系统根目录的路径。包中的普通文件会被复制到同名根目录位置，目录会被创建，符号链接会被重建。更新器先把整个 7z 数据流解压到 `/tmp` 下的临时目录，再逐项复制到根目录。

## 保留内容和删除标记

生成器不会把文件缺失当作删除。更新时只覆盖或新增包内的条目，因此用户文件不会因为目标镜像删除了某个文件而消失。

`/config` 默认属于本机配置并从差异中排除。`/config/system` 是发行版系统信息，允许进入更新包。用户目录、`/home`、运行时目录、设备目录、挂载目录和 `EFI/XJ380/root.bin` 也会被排除。

需要删除已有文件时，打包者必须显式传入相对路径。生成器会在 7z 中写入一个 0 字节的 `<原路径>.dis` 文件，例如 `system/old-driver.sys.dis`。更新器只在该文件确实为 0 字节、路径合法且属于允许的更新范围时删除 `system/old-driver.sys`。普通 `.dis` 文件不会触发删除。

## 生成

命令行和 Windows、Linux 上的图形界面都使用 `tools/xup_builder.py`。输入可以是已拆出的系统根目录，也可以是能由 7z 解压的安装 ISO 或磁盘镜像。XJ380 安装 ISO 中的 `system-payload.pak` 会被自动还原为可比较的系统根目录。

```bash
python3 tools/xup_builder.py \
  --base /path/to/base-image \
  --target /path/to/target-image \
  --output /path/to/update.xup \
  --delete system/old-driver.sys
```

可以使用 `--min-from X.X.YYMM-VV` 对发布流水线中的最低支持版本做一致性断言。该值必须与基座镜像的 `system_version` 相同。生成结果中的 `min_from` 应写入 `version-info.json` 的对应条目，检查器只会选择目标版本高于本机版本且不低于该累计基座的包。

Windows 可使用 `py tools\\xup_builder.py` 启动同一个图形界面或命令行工具。

需要可直接双击运行的 Windows 程序时，在 Windows Python 环境执行下面的命令。它会生成 `dist/XJ380-XUP-Builder.exe`。

```powershell
python -m pip install pyinstaller
powershell -ExecutionPolicy Bypass -File tools/build_xup_exe.ps1
```

生成的程序使用 Tk 图形界面，仍需要宿主机安装 7-Zip，或把 `7z.exe` 放入 `PATH`。

生成器需要宿主机上的 `7z`、`7zz`、`7za` 或 `7z.exe`。没有使用 `--delete` 时，命令输出的删除候选只用于提示，不会写入删除标记。
