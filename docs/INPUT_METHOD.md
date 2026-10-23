# 输入法系统与 XAPI 扩展

## 使用与构建

首次登录后，系统将镜像中的 `/apps/system/inmeth_pinyin.elf` 注册为
`xingji.pinyin` 并启用。输入法程序源代码位于 `user/inmeth_pinyin/`。
“设置 → 设备 → 输入法”可以轮换已安装项、启用直接输入或移除当前项。
移除最后一个输入法后，重启不会再次自动安装。

拼音输入使用小写字母，`v` 表示 ü，单引号分隔音节。
空格选择首项，数字 1–9 或鼠标点击选择对应项；`-` / `=`、PageUp / PageDown
翻页；Backspace 编辑，Esc 取消，Enter 提交拼音原文。
Ctrl+Space 切换中英文，Caps Lock 和大写字母直接输入。
有未完成拼音时切换英文或输入大写，将先提交拼音原文。

```sh
python3 tools/gen_ninja.py --out build.ninja
ninja -f build.ninja all
ninja -f build.ninja vdisk
python3 -m unittest discover -s tests -p 'test_input_method.py' -v
python3 -m unittest discover -s tests -p 'test_recoverable_mutex.py' -v
```

`ninja all` 生成 `out/inmeth_pinyin.elf`，镜像构建负责安装程序及词库许可证。
公开的单字读音数据来自 MIT 许可的
[pinyin-data v0.15.0](https://github.com/mozillazg/pinyin-data/tree/v0.15.0)，
原始数据、许可证、离线生成脚本均在输入法目录内；构建不下载词库。
需要更新索引时运行 `python3 user/inmeth_pinyin/generate_dictionary.py`。
许可证安装至 `/system/licenses/inmeth_pinyin/LICENSE.pinyin-data`。

## XAPI 编号

声明位于 `user/xapi/include/xime.h`，包装函数在 `user/xapi/xime.cpp`。
所有调用的第一个参数均为请求结构体指针；结构体需要设置
`size = sizeof(结构体)`、`version = XIME_ABI_VERSION`，其余字段先清零。
成功返回 0，失败返回负 errno；获取空事件队列返回 `-EAGAIN`。

| 编号 | 宏 | 包装函数 | 结构体 | 调用权限 |
| --- | --- | --- | --- | --- |
| 7474 | `XAPI_IME_REGISTER` | `xapi_ImeRegister` | `XImeRegistration` | 普通程序，仅注册自身 |
| 7475 | `XAPI_IME_ENUM` | `xapi_ImeEnum` | `XImeList` | 普通程序，只读列表 |
| 7476 | `XAPI_IME_GET_STATE` | `xapi_ImeGetState` | `XImeState` | 普通程序，只读状态 |
| 7477 | `XAPI_IME_SET_ACTIVE` | `xapi_ImeSetActive` | `XImeSelect` | 系统启动的设置程序 |
| 7478 | `XAPI_IME_UNREGISTER` | `xapi_ImeUnregister` | `XImeSelect` | 系统启动的设置程序 |
| 7479 | `XAPI_IME_ATTACH` | `xapi_ImeAttach` | `XImeSession` | 系统启动的当前输入法 |
| 7480 | `XAPI_IME_GET_EVENT` | `xapi_ImeGetEvent` | `XImeEvent` | 已绑定的输入法进程 |
| 7481 | `XAPI_IME_REPLY_EVENT` | `xapi_ImeReplyEvent` | `XImeReply` | 已绑定的输入法进程 |
| 7482 | `XAPI_IME_UPDATE_UI` | `xapi_ImeUpdateUi` | `XImeUi` | 已绑定的输入法进程 |
| 7483 | `XAPI_IME_SET_MODE` | `xapi_ImeSetMode` | `XImeMode` | 当前输入法或系统设置程序 |
| 7484 | `XAPI_IME_SET_CONTEXT` | `xapi_ImeSetContext` | `XImeContext` | 窗口所属进程 |

本扩展沿用 [XAPI 1.3](https://docs.xingjisoft.com/#/develop/xj380/XJ380_API_Spec_1_3)
的 `MSG_CHAR` UTF-8 语义，未引入 UTF-32 消息或新消息号。
一次 `MSG_CHAR` 的 `lData` 保存一个完整 UTF-8 字符，按内存字节顺序放入低位，
`hData` 为 0。例如“中”的 UTF-8 为 `e4 b8 ad`，`lData = 0xadb8e4`。
多字提交拆成多个完整字符消息；应用不能将 `lData` 截断成 `char`。

## 应用接入

内置文本输入框自动获得上下文。自绘编辑器应在焦点、控件或光标位置变化时调用：

```cpp
XImeContext context = {};
context.size = sizeof(context);
context.version = XIME_ABI_VERSION;
context.window = window_handle;
context.control = editor_id;
context.flags = XIME_CONTEXT_ENABLED;
context.caret_x = caret_x;
context.caret_y = caret_y;
xapi_ImeSetContext(&context);
```

坐标相对窗口客户区。切换至非文本控件时将 flags 设为 0；密码字段使用
`XIME_CONTEXT_ENABLED | XIME_CONTEXT_PASSWORD`，其按键不交给输入法。
登录界面禁用输入法。窗口句柄只用于查找内核窗口记录并验证进程归属。
文本编辑器、终端和浏览器地址/查找框已接入；其他自绘控件需要按上述方式接入。
字节型 `xapi_Getch` 逐字节返回 UTF-8，完整字符仍通过 `MSG_CHAR` 提供。

## 输入法程序接入

程序提交 ID 与显示名称即可注册，注册结构没有路径、默认项或任意 JSON 字段。
内核从当前进程的可执行文件路径生成安装记录。相同信息重复注册成功；
占用其他 ID 或同一程序使用多个 ID 会失败。最多安装 16 项。
注册不会启用输入法，也不授予配置文件或键盘访问权限。
内置拼音支持手动运行注册及 `--register` 注册后退出。

被用户选中后，内核以专用角色启动该程序。程序调用 ATTACH 获得 session，
循环 GET_EVENT；空队列应休眠后重试。RESET 事件用于清除组合状态，无需回复。
每次最多取出一个尚未回复的事件。处理后先 UPDATE_UI，再 REPLY_EVENT。
回复可以透传原消息、消费消息或提交 UTF-8 文本；UI 最多包含 9 个候选。
输入法不持有目标窗口指针，提交目标由内核会话与焦点决定。

每个回复绑定进程、session、context 和 sequence。伪造其他进程身份、过期焦点、
重复回复、未取出的事件、无效 UTF-8 和控制字符提交都会被拒绝。
焦点/控件变化、关闭、exec 会撤销旧上下文。fork/clone 不继承角色或配置访问范围。
输入法异常退出、2 秒未响应或事件队列溢出后，未回复的原消息按顺序回放，
已接受回复保留，旧会话失效；可以在设置中重新选择输入法。

## 内核、图层和配置

`OpenXJ380/kernel/syscall/message.cpp` 在消息投递前进入内核管理器。
IRQ 路径仅捕获有界按键记录，图形工作线程执行拦截、投递和渲染。
普通绘图层之上为输入法层（预留层 32765），其上为鼠标；创建新窗口或通知
也会维持这一顺序。候选点击先于普通窗口的激活处理。

配置由内核在根 `/settings.json` 的 `input_method` 成员中管理：

```json
{
  "input_method": {
    "version": 1,
    "active": "xingji.pinyin",
    "mode": "zh",
    "installed": [
      {"id": "xingji.pinyin", "name": "星际拼音", "executable": "/apps/system/inmeth_pinyin.elf"}
    ]
  }
}
```

其他根成员按原始 JSON 文本保存，包括大整数。配置限制 32 KiB、嵌套深度 24。
更新时写入并读回校验备份、重做记录及目标文件；启动时恢复有效重做记录或备份。
两个辅助文件为 `/settings.json.ime-new`、`/settings.json.ime-backup`。
当前 FAT 接口不提供原子替换；该恢复机制不能保证任意物理掉电情况下的原子性。

VFS 同时检查路径、解析后的节点、链接目标及 FAT 长短文件名标记。
普通应用通过 XAPI/POSIX 的读取、写入、创建、删除、改名、截断、映射等入口
不能访问这三个配置文件；也不能借助普通挂载或原始块设备绕过文件保护。
FAT 内部块 I/O 使用仅限当前内核调用线程的存储访问范围。
配置写入范围同样只在当前内核事务线程有效，结束即撤销。
设置程序本身也没有直接访问配置文件的权限；管理操作使用受限 XAPI。
`/apps/system/ctrlmenu.elf` 及其祖先目录受替换保护，普通启动/复制的程序
无法取得系统启动设置程序的管理角色。
这些保护覆盖本实现的文件/输入法接口；不代表已审计整个操作系统的安全隔离。

## 验证范围与限制

`tests/test_input_method.py` 使用 ASan/UBSan 执行实际拼音引擎、UTF-8 编解码、
内核配置服务及内核会话管理代码。会话测试使用任务/时钟/用户拷贝适配器，
不能替代真实调度器或窗口生命周期的运行测试。
`tests/test_recoverable_mutex.py` 执行真实互斥锁实现，检查活线程、已标记死亡但
仍在 CPU 上执行的线程都不会被夺锁，离开 CPU 的死亡线程才允许恢复。
图像解码、任务栏绘制及输入法服务使用这一受限恢复方式；普通互斥锁保持原语义。
`tests/ime_runtime_probe.cpp` 是供一次性镜像使用的访客测试程序，
会尝试受保护文件访问及注册权限，并将结果写到 `/users/ime-probe.txt`。

词库包含 425 个音节、50,569 个单字读音项及一组常用短语。
支持连续拼音的最长前缀选词和剩余部分继续转换；尚无大规模词频模型、
用户学习、联想或智能整句预测。

### 2026-10-23 验证记录

- `python3 tools/gen_ninja.py --out build.ninja` 和 `ninja -f build.ninja all` 完成。
- 输入法 4 项行为测试、锁恢复 1 项行为测试通过，使用 ASan/UBSan。
  构建图 28 项及控制中心启动生命周期 1 项回归通过。
- 全量 unittest 已执行的 43 项测试通过；`test_makefile_logs` 在类初始化时因
  仓库没有根 `Makefile` 报错，该项仍需迁移到 Ninja，不能将全量测试报告为全通过。
- 一次性 FAT 镜像内的权限探针 35 项通过，包含长名/大小写/短名访问、截断、
  POSIX/XAPI 改名、失败改名保留源文件、注册幂等、禁止越权绑定/选择/卸载。
- QEMU（4 CPU、2 GiB、PS/2）完成 GUI 登录，输入“你好中国ABCXYZhello”，
  其中 XYZ 使用 Caps Lock，验证空格/鼠标选词、中英文切换、整字删除；
  浏览器验证地址栏长中文裁剪、查找框候选定位及 UTF-8 退格。
- 设置界面验证选择/直接输入/移除，移除后重启不会自动重装；手动运行可重新注册。
- 最终桌面回归连续启动 15 个文件管理器，再打开控制中心，窗口正常绘制；
  GDB 读取四个 CPU 的调度禁用深度均为 0，调度启动门开启。
  USB 实机键盘/鼠标没有单独验证。

截图、串口日志及访客权限报告保留在宿主 `/tmp/xj380-ime-smoke/`。
测试没有写入仓库原有的 `XJ380.img`。
