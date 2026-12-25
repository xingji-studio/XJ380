# Runtime display modes

这份文档记录运行时分辨率功能的第一阶段接口。

## 当前实现

- 默认启动器会在最终 framebuffer 确定后只读枚举 GOP 模式，并将目录放入 `BOOT_CONFIG` 传递到内核。
- `BOOTX64-gop-probe.efi` 仍保留原有的诊断探测和模式恢复路径。
- 内核会过滤查询失败、零尺寸和无效 stride 的模式。
- 图形模块通过 XAPI 提供当前模式和模式目录查询。
- 图形模块已经提供模式切换请求和事务状态查询。VirGL 或 VMware SVGA 后端就绪后，GOP 目录中的合法模式会标记为可运行时切换。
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
`xapi_DisplayGetMode` 的 `index` 是过滤后的序号，返回记录中的 `mode_id` 是固件 GOP 原始模式编号。
`xapi_DisplaySetMode` 接受模式记录中的 `mode_id`。VirGL 后端支持的模式会额外带有
`XJ_DISPLAY_MODE_RUNTIME`，切换完成后 current 标记和状态查询会更新。
`xapi_DisplayGetChangeStatus` 返回带 generation 的事务状态，供后续异步后端切换使用。

## 能力标记

`XJ_DISPLAY_MODE_CURRENT` 表示当前正在使用的模式。

`XJ_DISPLAY_MODE_BOOT_ONLY` 表示模式由启动阶段的 GOP 目录提供。

`XJ_DISPLAY_MODE_RUNTIME` 表示后端可以在系统运行时完成切换。

当前 VirGL 和 VMware 实现保持 compositor 的逻辑画布尺寸不变，通过后端缩放提交到新的物理 scanout。
后续可以增加桌面逻辑尺寸同步，让窗口布局和应用坐标系一起重建。UEFI GOP 在 `ExitBootServices` 之后不能执行
`SetMode`，因此固件输出仍保持查询模式。

控制中心的系统页面会枚举这些模式并调用同一组 XAPI。切换请求是异步的，界面会显示应用中状态，完成后刷新当前模式。
