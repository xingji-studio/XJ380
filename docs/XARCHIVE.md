# XArchive 压缩文件管理器

XArchive 是 XJ380 的原生系统应用。普通系统和安装器环境都将它放在
`/apps/system/xarchive/xarchive.elf`。启动器可搜索“压缩”或“XArchive”，
原生 Shell 可直接输入 `xarchive`。桌面、文件管理器、启动器和快捷方式均可打开支持的归档。

## 格式

| 格式 | 浏览、校验和解压 | 创建 | 密码 |
| --- | --- | --- | --- |
| ZIP、ZIP64 | 支持 Store 和 Deflate | 支持，按需使用 ZIP64 | 可读 ZipCrypto 和 AES，写入使用 AES-256 |
| 7Z | 支持常见 LZMA、LZMA2 归档 | 支持 | AES-256，可选加密文件名 |
| RAR、RAR5 | 支持常见 RAR3/4 非固实包和 RAR5 普通、固实包 | 不支持 | 支持常见加密文件和加密文件名 |
| TAR | 支持 ustar、PAX、GNU 长文件名 | 支持 ustar 和 PAX 长路径 | 无 |
| TAR.GZ、TAR.BZ2、TAR.XZ、TAR.ZST | 支持 | 支持 | 无 |
| GZ、BZ2、XZ、ZST | 单文件 | 单文件 | 无 |
| ISO | 支持 ISO 9660 数据镜像 | 支持 ISO 9660 数据镜像 | 无 |

扩展名忽略大小写。压缩 TAR 也可以使用 `.tgz`、`.tbz`、`.tbz2`、`.txz`、`.tzst`。
单文件格式用去掉压缩后缀的名称解压，例如 `report.txt.gz` 解压为 `report.txt`。
打包目录或多个文件可选 TAR 加压缩层。ISO 功能只处理文件树，不制作启动盘或读取纯 UDF 镜像。

RAR4 固实归档、旧版无盐加密、部分特殊 7Z 编码组合（例如 AES 配合 BCJ2）不受支持。
旧 RAR3/4 密码支持最多 26 个基本多文种平面字符。每次操作接收一个密码。
同一非固实归档中的文件若使用不同密码，可按密码分批选择解压。

## 图形操作

1. 选择文件或文件夹。按住 Ctrl 单击可多选，Shift 单击可选择连续范围。
   “添加 ZIP”直接创建普通 ZIP。“新建归档”可设置格式、每卷大小和加密选项。
2. 如需密码，选择 ZIP 或 7Z，勾选 AES-256 并输入两次密码。7Z 还可以勾选“加密文件名”。
   开启后，浏览目录也需要密码。密码默认隐藏，关闭对话框后清空输入框。
3. 双击归档内的目录进行浏览。选择一个或多个文件、目录后点击“解压选中”，
   或者点击“解压全部”。选择目录会包含其子目录。解压保留从归档根目录开始的相对路径。
4. 确认解压位置。默认在归档旁建议一个同名目录，名称冲突时依次尝试 `_1`、`_2`。
   “校验”读取归档并检查格式提供的校验信息，不写出文件。纯 TAR 没有文件内容校验和。

Enter 打开所选项或确认对话框，Backspace 回上级，F5 刷新，F1 显示帮助。
Esc 在对话框中取消，在操作期间请求停止，在主界面退出。部分操作只能在条目或数据块之间停止。
单个文件的压缩后大小不可得时，图形列表显示 `--`。目录浏览输入框最长 255 字节。

## 分卷

- 创建时输入 `100M`、`1G` 等每卷上限，或直接输入字节数。K、M、G 按 1024 进位，
  也接受 KiB、MiB、GiB。留空创建单个文件。
- 写入方式是把归档字节流依次切成 `backup.7z.001`、`backup.7z.002` 等，
  ZIP 和其他格式也使用这套编号。打开任一卷时会从第一卷开始读取。各卷应放在同一目录中。
- 可读 RAR 的 `.part01.rar`、`.part02.rar` 或 `.rar`、`.r00` 序列，
  以及传统 ZIP 的 `.z01`、`.z02`、`.zip` 序列。传统 ZIP 分盘只读，暂不处理 ZIP64 分盘。
  卷名应保持原有位数且连续。若缺卷或截断，先补全文件再校验。
- 读取时按需切换卷，无须预先拼接。固实归档和压缩 TAR 可能仍需顺序解码前面的数据，
  只把选中的内容写入磁盘。创建 7Z 或 ISO 需要在 `/tmp` 留出临时文件空间。

## 命令行

```sh
xarchive --gui /users/admin/Documents
xarchive -c backup.zip "My Documents" notes.txt
xarchive -c backup.tar.zst Documents
xarchive -c log.txt.xz log.txt
xarchive -c data.iso Documents
xarchive -c private.zip Documents --password
xarchive -c private.7z Documents --encrypt-names --volume 100M
xarchive -l private.7z.001 --password
xarchive -t private.7z.001 --password
xarchive -x private.7z.001 -C ./output --select Documents/photos --select Documents/todo.txt --password
xarchive -x data.part01.rar -C ./unpacked
xarchive --help
```

创建格式由输出后缀决定。`--encrypt-names` 自动启用 7Z 密码。`--password` 本身不接收参数，
在 XJ380 上交互式调用时弹出密码框。重定向普通文件或管道时读取标准输入第一行。
密码最多 255 个 UTF-8 字节，不能为空。避免把明文密码写入命令或启动参数。

`--select` 可以重复，按归档内的完整路径或目录匹配，区分大小写，不展开通配符。
不指定则解压全部。`-C` 省略时使用当前工作目录。`-l` 列表中的星号表示加密条目，
未提供单项压缩大小的格式会在 Packed 列显示 0。退出码 0 表示成功，1 表示操作失败，2 表示参数无效。

## 文件与资源限制

- 不覆盖已有文件，也不向已有归档追加内容。创建失败会清理本次产生的归档或分卷。
  解压出错或取消时清理当前未完成的文件，已解压成功的文件保留。
- 拒绝绝对路径、`..`、FAT 尾随空格或点别名、链接、设备和稀疏条目。
  不还原所有者、特殊权限或时间戳。目录与文件访问沿用系统的授权流程。
- 归档索引按需增长，最多 131072 个条目。图形界面浏览本地文件夹时最多列出前 2048 项。
  创建时最多嵌套 32 层，完整路径最多 1023 字节，解压时还需为目标路径留出空间。
  普通 ustar 写入要求单个文件小于 8 GiB。实际文件大小仍受目标文件系统限制。
- 本说明安装于 `/system/docs/XARCHIVE.md`，第三方声明安装于 `/system/licenses/xarchive/NOTICE`。

## 构建与验证

```sh
python3 tools/gen_ninja.py --out build.ninja
./ninja -f build.ninja out/xarchive.elf
./ninja -f build.ninja all
python3 tests/test_xarchive.py
XARCHIVE_LARGE_TESTS=1 python3 tests/test_xarchive.py
PYTHONPATH=tools python3 tests/test_image_layout.py
./ninja -f build.ninja vdisk
```

编解码库由 `tools/xarchive_codecs.py` 使用项目内的源文件、C 编译器、`patch` 和 `ar` 构建。
原生程序通过 XAPI 访问文件，无需运行外部压缩程序。主机测试覆盖界面事件、命令行、
分卷、错误密码、选择性解压和跨工具生成的样本。可选大文件测试额外需要至少 5 GiB 可用空间。

格式参考包括 [ZIP 规范](https://pkware.cachefly.net/webdocs/casestudies/APPNOTE.TXT)、
[Deflate 规范](https://www.rfc-editor.org/rfc/rfc1951.html) 和
[RAR 5.0 格式说明](https://www.rarlab.com/technote.htm)。
