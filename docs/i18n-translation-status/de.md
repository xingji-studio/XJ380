# 德语翻译状态

当前为部分交付，尚未完成全部应用的德语翻译。语言代码保持 `de`。

## 覆盖与文件

| 资源根 / 应用 | 已译 / 基础条目 |
| --- | ---: |
| `translations/de/dock.json` | 9 / 9 |
| `translations/de/desktop.json` | 21 / 21 |
| `translations/de/system_ui.json` | 14 / 14 |
| `translations/de/system_notices.json` | 3 / 3 |
| `translations/de/alarmclock.json` | 62 / 62 |
| `translations/de/calc.json` | 2 / 2 |
| `translations/de/calendar.json` | 28 / 28 |
| 系统及其他应用合计 | 139 / 1577 |
| xPhoton | 0 / 106 |
| xMuon | 0 / 105 |
| 总计 | 139 / 1788 |

其余应用和根文件尚待逐条翻译；两个独立应用尚未修改。总数依据适配统一验收报告，尚未对所有当前基础资源重新计数。

## 静态校验

使用 `/tmp/xj380-i18n-translate-de-work/prepare.py` 生成临时文件，随后以 Python 的 JSON 解析器核对四个片段与对应 `en_US` 的 key 集、`tools/gen_i18n.py` 的 `signature`、换行数量；四个片段均通过。新增三个片段使用 `/tmp/xj380-i18n-translate-de-next/prepare.py` 准备，并用 Python 检查 key、printf 签名、换行及首尾空白，均通过。此局部检查不代表整个语言资源完整，也未完成重复 key、跨资源根及技术语法的全面审查。

## 术语、保留原文及风险

- 文件、设置、进程、终端、桌面、小组件分别使用 Dateien、Einstellungen、Prozesse、Terminal、Desktop、Widget；完整提示采用 Sie。
- `dock.ui.dock` 保留 Dock（界面术语）；`desktop.date.format` 保留 `%04d-%02d-%02d`（格式参数和顺序）。XJ380、PID 保留为产品名称或技术标识。
- 闹钟的 `alarmclock.elapsed_format`、`alarmclock.repeat_separator`、小时/分钟增减符号，以及日历的箭头和年份按钮符号保留原样，以维持格式与控件语法。日期格式保持年、月、日顺序；若需德国惯用日、月、年顺序，需代码支持调整参数顺序。
- 闹钟的加载和保存错误提示及 `calendar.arrows_change_month_year_home_today` 较长，需要检查布局。
- `desktop.ui.welcome_to_xj380_right_click_the_desktop_to_change_widget_layout` 和两个 `desktop.notice.cannot_*` 较长，需统一验收时检查布局；`desktop.ui.move_widgets` 的实际交互是否为移动或切换位置需结合界面确认。

未执行功能测试，待主会话统一验收。
