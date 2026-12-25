# Runtime display modes

这份文档记录运行时分辨率功能的接口和发现链路。

## 当前实现

- 默认启动器会在最终 framebuffer 确定后只读枚举 GOP 模式，并将目录放入 `BOOT_CONFIG` 传递到内核。
- `BOOTX64-gop-probe.efi` 仍保留原有的诊断探测和模式恢复路径。
- 内核会过滤查询失败、零尺寸和无效 stride 的模式。
- 内核拥有唯一的模式目录。启动阶段的 GOP 记录只是固件输入，GPU 后端就绪后会复制一份经过后端验证的目录到内核。
- VMware SVGA 提供只读的尺寸上限检查。只有通过该检查的记录才会进入 VMware 运行时目录，记录带有后端来源和验证标记。
- 图形模块通过 XAPI 提供内核目录和当前模式查询。设置界面与其他 XAPI 客户端都不能自行解析 GOP、EDID 或虚拟机设备寄存器。
- 图形模块已经提供模式切换请求和事务状态查询。VirGL 或 VMware SVGA 后端就绪后，内核目录中的合法模式会标记为可运行时切换。
- VirGL 和 VMware 切换会在显示 worker 中重启显示代际、重新配置 scanout，并将当前 compositor 画面缩放到目标输出尺寸。
- Intel 和固件输出仍然只提供查询，切换请求会安全返回 `-EOPNOTSUPP`。
- 每条记录都带有 ABI 版本、模式 ID、尺寸、stride、像素格式和能力标记。

用户态接口位于 `user/xapi/include/xguiapi.h`。

```cpp
INT64 xapi_DisplayGetModeCount();
INT64 xapi_DisplayGetMode(UINT32 index, XJDisplayMode *mode);
INT64 xapi_DisplayGetCurrent(XJDisplayMode *mode);
INT64 xapi_DisplaySetMode(UINT32 mode_id);
INT64 xapi_DisplayGetChangeStatus(XJDisplayModeChangeStatus *status);
```

查询接口成功返回 0，失败返回负的 errno。`xapi_DisplayGetModeCount` 直接返回非负数量。
`xapi_DisplayGetMode` 的 `index` 是内核目录中的序号，返回记录中的 `mode_id` 由对应显示后端分配。
`xapi_DisplaySetMode` 接受模式记录中的 `mode_id`。VirGL 后端支持的模式会额外带有
`XJ_DISPLAY_MODE_RUNTIME`，切换完成后 current 标记和状态查询会更新。
`xapi_DisplayGetChangeStatus` 返回带 generation 的事务状态，供后续异步后端切换使用。

## 能力标记

`XJ_DISPLAY_MODE_CURRENT` 表示当前正在使用的模式。

`XJ_DISPLAY_MODE_BOOT_ONLY` 表示模式由启动阶段的 GOP 目录提供。

`XJ_DISPLAY_MODE_RUNTIME` 表示后端可以在系统运行时完成切换。

`XJ_DISPLAY_MODE_PREFERRED` 表示后端选择的首选记录，`XJ_DISPLAY_MODE_NATIVE` 表示启动时的
framebuffer 尺寸。`XJ_DISPLAY_MODE_VALIDATED` 表示记录已经通过至少一个提供者验证，
`XJ_DISPLAY_MODE_CANDIDATE` 只用于没有后端目录时的保守候选记录。

`source` 和 `validation` 字段分别记录目录来源与验证层级。当前值包括 GOP、backend、EDID 和
generated。后端目录发布时内核会重新写入 ABI、来源、验证和能力字段，并复制记录，因此 XAPI
不会保留模块内存指针。

这条链路使用 XJ380 自有数据结构和后端检查。没有从 GPL 实现复制或链接显示模式发现代码。

当前 VirGL 和 VMware 实现保持 compositor 的逻辑画布尺寸不变，通过后端缩放提交到新的物理 scanout。
后续可以增加桌面逻辑尺寸同步，让窗口布局和应用坐标系一起重建。UEFI GOP 在 `ExitBootServices` 之后不能执行
`SetMode`，因此固件输出仍保持查询模式。

控制中心的系统页面会枚举这些模式并调用同一组 XAPI。切换请求是异步的，界面会显示应用中状态，完成后刷新当前模式。
