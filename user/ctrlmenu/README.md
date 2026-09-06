# 控制中心页面配置

控制台页面由镜像中的 `/system/resources/ctrlmenu.settings` 生成；仓库源文件是
`resources/ctrlmenu.settings`。文件使用 UTF-8 文本，每行一个声明，字段以 `|` 分隔，空行和
以 `#` 开头的行会被忽略。

页面必须从 `page|标识|侧栏标题` 开始。页面内支持：

- `h1|文字`、`h2|文字`、`h3|文字`
- `text|文字`
- `value|左侧文字|右侧值`
- `button|文字|值|按钮文字|action`
- `input|文字|值|按钮文字|action`
- `switch|文字|说明|状态值|action`
- `divider`、`space|像素`
- `dynamic|default_apps`、`dynamic|network_status`

普通文字可直接写在值字段中，也可以写成 `中文^English`，控制中心会按当前语言显示。
动态值以 `@` 开头，目前包含 `@os_version`、
`@system_version`、`@kernel_version`、`@cpu`、`@memory`、`@resolution`、
`@memory_mb`、`@show_hardware_usage`、`@background`、`@ctrlmenu_background`、`@current_time`、
`@timezone`、`@language`、`@wheel_reverse`、`@show_log_overlay`、`@record_logs`、`@show_log_graphics`、
`@show_log_network`、`@show_log_driver`、`@show_log_debug` 和 `@show_log_kernel`。
用户设置保存在 `/users/<用户名>/settings.json`。其中 `background` 是桌面壁纸，`ctrlmenu_background` 同时用于控制中心和登录界面，默认分别为 `background2.png` 和 `background3.png`；`show_hardware_usage` 控制桌面顶栏的硬件利用率，默认为开启；`wheel_reverse` 是在用户登录时恢复的全局鼠标滚轮方向设置；`show_log_overlay` 控制屏幕右下角实时日志框的显示；`record_logs` 控制系统与内核日志记录；`show_log_*` 控制日志框内的分类过滤（包括图形、网络、硬件驱动、调试和通用内核类）。JSON 对象的键名与样式文件中的 `@` 动态值名称对应；缺少的键会在首次读取时按默认值创建。可写设置仍需要在 `cm_settings.cpp` 的 action 分派中绑定后端，以免配置文件获得任意系统调用能力。

