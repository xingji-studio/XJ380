# 运行时分辨率

在控制中心的「控制台 → 系统 → 显示」打开分辨率下拉框。列表打开时会显示带「默认」标记的推荐项。滚轮、方向键、Page Up、Page Down、Home 和 End 都能浏览列表。切换成功后，屏幕中央的蓝色弹窗显示新分辨率和剩余秒数。点「确定」或按 Enter 保留，点「取消」或按 Esc 恢复。弹窗打开时，背后的设置不响应点击。内核从成功切换开始计时，15 秒内未确认会恢复之前的模式，关闭控制中心也不会取消这个保护。

## 模式从哪里来

- 默认启动器在最终确定 framebuffer 后只读枚举 GOP，通过 `BOOT_CONFIG` 交接模式和活动连接器的 EDID 原始块。`BOOTX64-gop-probe.efi` 保留单独的诊断和恢复路径。退出 UEFI Boot Services 后不再调用 GOP 的 `SetMode`。
- 内核过滤无效的尺寸、查询结果和 stride，使用 XJ380 自有的 EDID 解析器提取标准时序和详细时序。GPU 后端将当前模式、常用尺寸和 EDID 合并去重。通过尺寸、像素数、fbdev 容量及设备能力检查后，内核复制并发布一份目录。设置和 XAPI 均使用这份目录。
- VMware SVGA 通过独立的 `MAX_WIDTH` 和 `MAX_HEIGHT` 寄存器获取输出上限。窗口当前为 1280×768 时，可以直接选择设备支持的 1920×1080、2560×1440 或 3840×2160，稍后再进入全屏。VMX 的手动上限会影响设备报告的能力。
- VMware CPU 输出还可用较小的物理输出显示较大的逻辑桌面。列表会标明「平移」。视口跟随鼠标，按原始像素显示，移到屏幕边缘即可到达桌面的对应边缘。此模式不计入自动推荐。若需要完整的 4K 物理输出，虚拟适配器必须允许该尺寸。
- 默认推荐先检查直接输出模式的宽、高能否同时放入可见区域。在符合条件的模式里优先采用 EDID 首选时序，其次按像素数从大到小选择。若窗口比所有直接输出模式都小，则采用最小的直接输出模式。手动选择和固定分辨率仍使用完整的已验证目录。当前实现的上限为 8,388,608 像素。启动后端未就绪时保留固件目录。Intel 和仅有固件输出的设备仍然只支持查询。
- 显示模式枚举、验证和视口计算为本项目自有实现，不包含 Linux 的 GPL 源码。

## 虚拟机的可见范围

VMware 后端优先读取 `guestinfo.xj380.viewport` 中的 `宽x高`，如 `1718x918`。提示缺失或无效时尝试 VMware 屏幕尺寸查询。VirtIO 使用设备报告的首个输出尺寸。缺少有效提示时采用启动帧缓冲尺寸作为保守上限。启动日志中的 `display bounds` 记录尺寸和来源，`display default mode` 记录最终推荐值。

在 Windows 上可以先让 Workstation 显示目标窗口，保留计划使用的侧栏和工具栏，再对已关机的虚拟机运行以下命令。

```powershell
python.exe tools\vmware_viewport.py "C:\VMs\XJ380\XJ380.vmx" --start
```

工具测量前台 Workstation 窗口的控制台或关机页，更新指定 VMX 的一项 GuestInfo 提示，然后启动虚拟机。省略 `--start` 只更新提示，省略路径与 `--start` 则只测量。未找到可测区域时会移除该提示，交由来宾检测。提示仅在启动时读取，运行中移动或缩放宿主窗口不会触发分辨率切换。直接打开 VMX 会沿用上一次写入的尺寸。

## 切换与保存

显示工作线程等上一帧和显示操作结束，预分配新桌面、系统图层、全屏窗口、输出镜像及合成表面。设备接受新尺寸后再发布新布局。帧缓冲的地址空间保持稳定，页大小和行跨度随分辨率变化。已映射 `/dev/fb0` 的客户端应重新查询布局，按需重新映射。

桌面、任务栏、登录页及全屏应用收到 `MSG_RESIZE`，其中 `hData` 和 `lData` 分别是客户区的新宽度和高度。桌面重新载入壁纸和图标布局，最大化窗口随工作区变化，普通窗口保留客户区大小并调整到可操作的位置。切换和回退走相同流程。

只有用户确认后才保存到 `/config/graphics/display.conf`。首次启动或选择推荐项保存为 `mode=default` 后，每次启动都会按可见范围和设备能力重新计算推荐项。其他选项保存为 `mode=fixed`，按宽高重新查找目录。固定尺寸不可用时保留启动模式。启动恢复不再弹窗。用户直接选择当前模式也能更新策略，无需重新切换。

## XAPI

用户态声明见 `user/xapi/include/xguiapi.h`，共享记录见 `include/graphics/display_mode.h`。

```cpp
INT64 xapi_DisplayGetModeCount();
INT64 xapi_DisplayGetMode(UINT32 index, XJDisplayMode *mode);
INT64 xapi_DisplayGetCurrent(XJDisplayMode *mode);
INT64 xapi_DisplaySetMode(UINT32 mode_id);
INT64 xapi_DisplayConfirmMode(UINT32 mode_id);
INT64 xapi_DisplayGetChangeStatus(XJDisplayModeChangeStatus *status);
```

数量查询直接返回非负数量。其他接口成功时返回 0，失败时返回负 errno。按从 0 开始的序号枚举，切换时传入记录的 `mode_id`。模式 ID 只对当前目录有效，持久化使用策略和尺寸。

`xapi_DisplaySetMode` 异步提交请求。状态处于 `QUEUED`、`APPLYING` 或 `CONFIRMING` 时，新请求返回 `-EBUSY`。处于 `XJ_DISPLAY_CHANGE_CONFIRMING` 时，`result` 是向上取整的剩余秒数。将 `requested_mode_id` 传给 `xapi_DisplayConfirmMode` 可确认，将 `XJ_DISPLAY_MODE_REVERT` 传给它可立即回退。状态的 `generation` 在事务变化时递增，倒计时需要定期查询。超时回退的最终状态为 `XJ_DISPLAY_CHANGE_ROLLED_BACK`，结果为 `-ETIMEDOUT`。手动回退的结果为 0。保存失败时当前输出仍生效，`COMPLETE` 状态的 `result` 返回保存错误。

| 记录标记 | 含义 |
| --- | --- |
| `XJ_DISPLAY_MODE_CURRENT` | 当前正在使用 |
| `XJ_DISPLAY_MODE_BOOT_ONLY` | 仅启动阶段可用 |
| `XJ_DISPLAY_MODE_RUNTIME` | 可以提交运行时切换 |
| `XJ_DISPLAY_MODE_DEFAULT` | 动态推荐，列表标注「默认」 |
| `XJ_DISPLAY_MODE_PREFERRED` | 首选时序或后端选择的首选项 |
| `XJ_DISPLAY_MODE_NATIVE` | 后端初始输出尺寸 |
| `XJ_DISPLAY_MODE_VALIDATED` | 已由提供者验证，具体层级见 `validation` |
| `XJ_DISPLAY_MODE_CANDIDATE` | 后端目录就绪前的候选记录 |
| `XJ_DISPLAY_MODE_PANNING` | 逻辑桌面大于视口，`reserved` 的高 16 位为物理宽度，低 16 位为物理高度 |

## VMware 验收

在装有 Workstation、Windows Python 和 WSL 的本机，从全新构建且未创建账户的 `XJ380.img` 运行以下测试。使用一个全新的输出目录。

```bash
./ninja -f build.ninja vdisk
PYTHONPATH=. python3 tests/run_display_modes_vmware.py --artifact-dir .cache/display-acceptance \
    --viewport 1718x918 --expected-default 1600x900
```

测试创建独立的 NVMe 虚拟机和 VMDK，关闭来宾网络，使用仅监听回环地址的认证控制台。脚本通过键鼠进入系统设置，比较串口记录和实际控制台像素，检查首次启动尺寸、640×480 的弹窗、720p 背景点击隔离、1440p 倒计时和超时、4K 手动回退及 1080p 确认后返回桌面。截图和 `result.json` 位于指定目录。该用例需要 Workstation 默认虚拟适配器支持直接输出 4K。

额外验收时，先选择推荐模式并确认，再把测试机显示限制改为 1280×1024 并冷启动。检查推荐项随设备更新，高分辨率标注「平移」，移动鼠标到不同边缘显示不同区域。固定尺寸测试应检查再次启动时登录页和桌面均使用保存的尺寸。
