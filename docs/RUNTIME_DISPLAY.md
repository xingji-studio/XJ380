# Runtime display modes

这份文档记录运行时分辨率功能的第一阶段接口。

## 当前实现

- 默认启动器会在最终 framebuffer 确定后只读枚举 GOP 模式，并将目录放入 `BOOT_CONFIG` 传递到内核。
- `BOOTX64-gop-probe.efi` 仍保留原有的诊断探测和模式恢复路径。
- 内核会过滤查询失败、零尺寸和无效 stride 的模式。
- 图形模块通过 XAPI 提供当前模式和模式目录查询。
- 每条记录都带有 ABI 版本、模式 ID、尺寸、stride、像素格式和能力标记。

用户态接口位于 `user/xapi/include/xguiapi.h`。

```cpp
INT64 xapi_DisplayGetModeCount();
INT64 xapi_DisplayGetMode(UINT32 index, XJDisplayMode *mode);
INT64 xapi_DisplayGetCurrent(XJDisplayMode *mode);
```

`xapi_DisplayGetModeCount` 返回非负数量。其余两个接口成功返回 0，失败返回负的 errno。
`xapi_DisplayGetMode` 的 `index` 是过滤后的序号，返回记录中的 `mode_id` 是固件 GOP 原始模式编号。

## 能力标记

`XJ_DISPLAY_MODE_CURRENT` 表示当前正在使用的模式。

`XJ_DISPLAY_MODE_BOOT_ONLY` 表示模式由启动阶段的 GOP 目录提供。

`XJ_DISPLAY_MODE_RUNTIME` 预留给可以在系统运行时完成原子切换的 GPU 后端。

当前阶段只提供目录查询。UEFI GOP 在 `ExitBootServices` 之后不能执行 `SetMode`，因此普通固件输出仍需要后续的后端切换实现或重启应用策略。
