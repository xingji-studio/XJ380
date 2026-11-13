# 多语言翻译统一验收

验收日期：2026-11-13。覆盖 `zh_CN`、`en_US`、`zh_MS`、`zh_TW`、`ja_JP`、`fr`、`de`，
语言 ID 与菜单顺序保持 0～6。`zh_TW` 的显示名为“繁體中文（中國台灣）”。

## 资源完整性

| 资源归属 | 每种语言的键数 | 检查结果 |
| --- | ---: | --- |
| 主仓库 `translations/` | 1577 | 七种语言文件和键集合一致 |
| xPhoton `user/xphoton/translations/` | 106 | 七种语言完整，资源保留在独立仓库内 |
| xMuon `user/browser/translations/` | 105 | 七种语言完整，资源保留在独立仓库内 |
| 合计 | 1788 | 七种语言共 12516 条非空译文 |

严格生成合并目录通过；没有重复键、缺失键或空译文。新增语言逐文件核对完整 printf
占位符（含宽度、精度及 `%%`）、换行数量和拼接边界空白。`zh_MS` 保留用户的特殊文风。
用户保护的桌面日期样例调整了数字补零，但参数类型和顺序一致，作为明确例外保留。

本轮未修改下列两个文件；验收前后的 SHA-256 一致：

| 文件 | SHA-256 |
| --- | --- |
| `translations/zh_MS/dock.json` | `2647644201bd18ee4ddae3400f8fd93a7599cdffafdef0937044bb57932321dc` |
| `translations/zh_MS/desktop.json` | `05d3a3553c9a7e633eae7b6f6ddbd7e1e727be2af50c6ce37e45b66dca9a2ebe` |

## 验收中修复的问题

- StardustUI 三个示例的语言初始化原来只在 Windows/Linux 入口执行，XJ380 原生入口
  会继续显示英文。初始化移到共用实现入口，并在实际原生进程中检查所用语言和返回译文。
- XML 查看器已有代码和翻译，但遗漏在构建、镜像安装列表之外；补齐编译与内置应用安装。
- xPhoton 工具栏和底部缩放区按译文测量按钮宽度；长按钮标签可换行。
- 控制中心的配置按钮按原生控件实际字体和边距从右侧排列，输入框预留相应空间，
  修复德语“浏览”与“更改”重叠；长操作说明在卡片中换行。
- 修复闹钟、日历、任务管理器、文本编辑器、权限示例、拼音设置、网络配置和 XML 查看器中
  长译文被截断、相邻区域重叠的问题。文本编辑器绘制和命中检测使用相同的按钮尺寸。
- 扩展验收脚本至七种语言、30 个应用，使用当前构建产物、实际桌面窗口和正常登录流程；
  截图后通过测试镜像中的确认文件继续，避免固定延时导致应用已关闭或截错窗口。
  详细页面检查经实际授权弹窗访问网络状态和外观文件，并将观察记录按帧写入临时镜像，
  避免串口丢字影响页面完成判定。

## 编译与宿主测试

- 主工作区及独立验收工作区的 `./ninja -f build.ninja all -j6` 均通过。
- 宿主回归共 121 项：120 项通过，1 项跳过（可选的 4 GiB XArchive 大文件检查）。
  覆盖目录生成、下拉菜单、构建集成、控制中心刷新、文本排版、应用逻辑、权限和截图接口。
  最后一次控制中心布局修改后，重新完整构建，并通过相关的 12 项回归。
- 提取全部译文中的 1456 个可见 Unicode 码点，使用系统现有字体，分别经 UI/等宽接口，
  在 12/20 两种字号调用真实测量与栅格化实现；5824 组检查通过 ASan/UBSan，未发现缺字。

## QEMU 显示与交互

七种语言分别启动以下 30 个应用，共取得 210 份窗口截图；每项检查进程、窗口、
实际语言 ID 和有效截图。独立验收矩阵记录所用样本及截图 SHA-256。

`calc`、`calendar`、`alarmclock`、`taskmgr`、`texter`、`shell`、`xarchive`、`gallery`、
`picturer`、`xphoton`、`browser`、`permission-demo`、`helloworld`、`layout`、`duckchat`、
`installer`、`fmanager`、`ctrlmenu`、`launcher`、`elfrun`、`xjver`、`netcfg`、
`pinyin_settings`、`filedlg`、`chat`、`animation-demo`、`highlight-demo`、`cp537`、
`xmlviewer`、`snippingtool`。

三个 StardustUI 示例另对七种语言共 21 次实际翻译调用核对：调用者语言须与系统设置一致，
返回值须与对应目录的译文一致。结合截图复核，确认修复的是实际原生入口。

控制中心另外使用德语、法语和 `zh_MS` 逐页检查全部 8 个配置页，并检查系统、外观、
设备、账户页面滚动后的内容；检查通过，长按钮、输入框及账户安全操作的排布正常。

真实控制中心下拉菜单验证通过：拒绝设置权限不更改语言、批准后鼠标选择成功、键盘依次
选择七种语言、点击外部和 Esc 取消、保存语言 ID，以及普通用户与 Root 的设置隔离。

上述检查使用独立 FAT32 临时镜像和 4 CPU TCG 虚拟机。浏览器检查离线起始页；安装器
检查提示页面，未执行磁盘安装；截图工具通过实际权限提示。覆盖的是按所选语言启动与
相应配置操作的显示效果，不代表已遍历所有应用操作或已打开进程的即时语言重载。

## 复查入口

```bash
python3 tools/gen_i18n.py --strict --out /tmp/xj380-i18n-review.h
./ninja -f build.ninja all -j6
PYTHONPATH=tests python3 -m unittest test_i18n test_dropdown test_gen_ninja test_ctrlmenu_refresh test_app_text_layout test_text_layout test_xphoton test_permission_clients test_launcher_ui test_permissions test_paint_controls test_fmanager_refresh test_gallery test_installer_native_ui test_login_input_settings test_login_lifecycle test_picturer test_screen_capture_security test_settings_notice test_settings_reads test_window_paint test_xarchive test_screen_capture test_browser_fetch
python3 tests/run_i18n_apps_qemu.py --help
python3 tests/run_dropdown_qemu.py --help
python3 tests/run_app_text_audit.py --help
```

本次完整日志、矩阵和截图位于验收机器的
`/tmp/xj380-i18n-translation-acceptance/`；该目录不提交到仓库。
