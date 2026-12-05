# Mesa 与 Minecraft 隔离分支

此分支保存 VirGL 捕获纹理与着色器视图复用的候选补丁，以及 Minecraft 1.20.4 + Java 17 对照测试的准备工作。分支从共享 XSK2.1 的 `adbbfd8a` 建立。双方正在集成的图形、窗口和内核依赖以 XSK2.1 合并结果为准。

## XSK2.1 原生 Mesa 候选（2026-12-05）

主仓 `6bf82551` 直接基于 `XSK2.1@e29db13f`，引用 OpenXJ380 `ca7f9d49`。两个仓库均用本地分支 `codex/xsk21-mesa-wayland` 保存。候选共用 `GfxCapturedImage` 所有权和旧的 `gfx_retained_image_*` 转发，沿用 Paint 的缩放保留和显示 BUSY 接口。VirGL 使用保留旧命令语义的 `exchange_batchv`，Wayland 通过产品的窗口 syscall 发布 DMA-BUF 捕获。

完整构建和生产 ext4 镜像通过，首次注册进入普通桌面并启动 Dock。KVM、VirGL 和 WSLg 的 RTX 5060 Laptop GPU 跑过 Mesa 26.2.7 小齿轮生命周期，正常退出、强制退出和重启三个阶段共 141 帧 GPU 呈现。六次尺寸变化、90 次并发 2D 更新、PRIME 跨进程共享和只读 ext4 检查通过。八项宿主回归通过。桌面图标拖动测试的夹具在原基线和候选都因找不到预期函数而失败。 [验收记录](evidence/xsk21-mesa-wayland-20261205.json)

齿轮验收镜像使用锁定的 Mesa 运行包。此候选的 Minecraft 1.20.4 + Java 17 启动、相对鼠标、发行镜像运行包集成和 HD 520 帧率仍待验证。

## XSK2.1 原生 Minecraft 客户端（2026-12-05）

本地 `codex/xsk21-minecraft-native` 保存主仓 `3bcd8e49` 与 OpenXJ380 `cab714db`。候选继承已通过小齿轮验收的 `6bf82551`，补齐 Linux 长启动参数、原生 Wayland 键盘及相对鼠标，以及 ext4 只读共享映射。此轮由冻结镜像提供 Java 17、Mesa 26.2.7 与原版 Minecraft 1.20.4。发行镜像独立构建运行包仍待验收。

普通桌面双击快捷方式后启动原生 Wayland 窗口。演示世界完成移动、跳跃、正反双轴转向、存档、退出和关机。固定场景在 854×480、12 区块视距、383 个可见区块下采样 60 秒，F3 中位数为 12 FPS，范围为 9–15 FPS。窗口生命周期内的 8,775 帧全部经 VirGL 呈现，CPU 回读为零。读回 `playerdata` 的位置和朝向与最后一次 F3 画面一致。用同一镜像和原始启动器复验了从桌面进入主菜单、正常退出和关机。实机 HD 520、高帧率与正式登录验收仍待进行。 [验收记录](evidence/xsk21-minecraft-native-20261205.json)

两种 VirGL 渲染回复轮询方式已在 `3bcd8e49` 上构建。隔离候选 `a0411a17` 先读取 VirtIO 完成环，每隔 8 毫秒、收取回执前和超时前检查设备状态。图形模块的 214 个动态导入和 5 个导出一致，复位、DMA 队列和 VirGL 扫描面三项宿主检查通过。两组测试盘仅图形模块不同，核对了另外 93 项文件及同一份存档。

两组均使用 KVM/VirGL、WSLg D3D12、RTX 5060 Laptop GPU 和同一份 1 毫秒宿主围栏轮询模块。Minecraft 1.20.4 + Java 17 在 854×480 原生 Wayland 窗口中，以 12 区块视距、383 个可见区块和同一机位各采样 60 秒。两组的 20 个样本均通过宿主负载和区块状态检查。

| 指标 | 每轮读取 PCI | 优先读取完成环 |
| --- | ---: | ---: |
| F3 中位数（FPS） | 11 | 19 |
| F3 范围（FPS） | 9–15 | 16–20 |
| 每次渲染回执等待的 PCI 状态读取 | 1.692 | 1.193 |
| 原生窗口 GPU 帧数 | 10,163 | 11,462 |

两组均通过移动、正反双轴鼠标、音效、存档读回、正常关机及只读 ext4 检查，来宾 CPU 回读为零。首次候选在宿主并行编译时得到的 9 FPS 已记录为带负载样本。复测后额外采集 18 秒来宾调度计数，定位到 vCPU 0 上的 `graphics2d`、Minecraft `Server thread` 和 `graphics`。该计数用于识别线程分布。优化组在正式帧率采样中的 vCPU 0 线程占用为 89.9%。

已对 `XSK2.1@e616056c` 和 `a0411a17` 做隔离三方合并预演，窗口文件的改动可自动合并，保留了当前 Dock 资源改动。本轮共回收约 11.76 GiB 测试盘、提取分区和录波。 [配对测量与验收记录](evidence/xsk21-virgl-reply-wait-20261205.json)

## XSK2.1 图形工作线程放置（2026-12-05）

本地 `codex/xsk21-gfx-worker-placement` 保存主仓 `75fed74c` 与 OpenXJ380 `a1d11ad8`。候选在创建 `graphics2d` 工作线程时优先选用队列最短的已初始化 AP，单核时回退到现有放置方式。默认调度入口、任务布局及 289 个内核导出一致。两份内核用同批次源码构建，只有 `graphics2d` 的 `platform.o` 不同。两个来宾中只有内核内容不同，另外 93 项文件及演示存档一致。工作线程、调度器、图形队列和 Paint 的九项宿主测试通过。

Minecraft 1.20.4 + Java 17 从普通桌面打开原生 Wayland 窗口。每组在 854×480、12 区块视距和 383 个可见区块的同一机位采样 60 秒，取 20 个 F3 读数。宿主为 KVM/VirGL、WSLg D3D12 和 RTX 5060 Laptop GPU，两组均使用同一份 1 毫秒的宿主诊断围栏轮询模块。

| 指标 | 默认放置 | 优先 AP |
| --- | ---: | ---: |
| `graphics2d` 所在 vCPU | 0 | 1 |
| F3 中位数（FPS） | 11.5 | 14 |
| F3 范围（FPS） | 6–16 | 10–17 |
| 原生窗口 GPU 帧数 | 8,433 | 8,828 |

正式采样后，默认组的游戏服务端主要在 vCPU 0，AP 组的服务端和渲染线程都主要在 vCPU 3。单次配对提升了 2.5 FPS。两组均通过移动、双轴鼠标、原版按钮音效、存档读回和正常关机。合计 17,261 个窗口帧走 GPU，来宾 CPU 回读为零。

字节一致的 `a0411a17` 原版复测有两个采样区间与宿主其他测试重叠，均排除出帧率对照。复测通过移动、双轴鼠标及玩家数据读回。观察器在世界保存完成前达到 20 分钟上限，以宿主 QMP 关机结束。继续以先前验收的 `a0411a17` 为运行基线，AP 放置留在实验分支。与 `XSK2.1@e616056c` 的隔离合并预演通过。测试盘、录波、构建副本和临时内核已回收。 [配对记录](evidence/xsk21-graphics2d-placement-20261205.json)

同一宿主的 QEMU 10.2.1 在无盘、暂停状态下成功初始化默认 `virtio-vga-gl`，以及启用 `blob=on,hostmem=256M` 的实例。QMP 回读确认属性已生效。来宾 blob 映射和 Vulkan 渲染仍待验证。

## XSK2.1 原生窗口局部刷新（2026-12-05）

本地 `codex/xsk21-virgl-window-damage` 的 `e13d3e6b` 基于 `a0411a17` 和 OpenXJ380 `cab714db`。当新的不透明 GPU 图像覆盖同一个客户区，并替换当前代的同尺寸图像时，`graphics/window_gpu.cpp` 只把客户区交给现有损伤队列。首次发布、尺寸变化及填充边缘仍走整屏刷新。窗口发布夹具验证了坐标和尺寸变化、之前带透明度的图层、裁剪、填充和捕获 FD 生命周期。两个合成损伤测试和设备局部呈现测试通过。设备测试在沙箱内保留 ASan 和 UBSan，关闭了无法运行的 LeakSanitizer。

两份 `graphics.sys` 用同一 Ninja 构建图生成。103 个对象一致，只有窗口发布对象不同，214 个动态导入和 5 个导出一致。核对的 94 个来宾文件只有图形模块不同，两轮串口 Build ID 分别与构建产物一致。使用同一内核、EFI 绑定、演示存档及原版运行包。

宿主为 KVM/VirGL、WSLg D3D12 和 RTX 5060 Laptop GPU，使用同一份 1 毫秒宿主诊断围栏轮询模块。Minecraft 1.20.4 + Java 17 从普通桌面进入 854×480 原生 Wayland 窗口。两组在 12 区块视距、383 个可见区块和同一机位下各采样 60 秒，取 20 个 F3 读数。两组的首次采样均与其他 QEMU 有重叠，表中使用宿主检查通过的同机位复测。

| 指标 | 整屏刷新 | 客户区刷新 |
| --- | ---: | ---: |
| F3 中位数（FPS） | 14 | 14.5 |
| F3 范围（FPS） | 10–20 | 10–20 |
| 每次扫描输出 GPU 拷贝的中位像素数 | 983,040 | 409,920 |
| 整屏拷贝占已记录拷贝的比例 | 92.4% | 3.7% |
| GPU 拷贝阶段中位耗时（毫秒） | 2.102 | 2.055 |
| 整屏 `RESOURCE_FLUSH` 中位耗时（毫秒） | 6.971 | 9.893 |

拷贝统计覆盖两轮达到 4 MiB 上限前保留的图形日志，包含启动阶段。局部版少拷贝约 58% 的像素，驱动切换输出缓冲区后仍提交整屏 `RESOURCE_FLUSH`。一次配对的 0.5 FPS 差距不足以确认帧率提升。运行基线继续用 `a0411a17`，局部版留在实验分支。后续按帧对齐来宾提交、宿主围栏和整屏刷新完成时间，定位呈现等待。Intel HD 520 实机帧率和 Vulkan 来宾渲染仍待验收。

两轮均通过移动、正反双轴鼠标、存档读回、按钮音效、正常关机和只读 ext4 检查。22,930 个原生窗口帧全部由 GPU 呈现，捕获时无 CPU 回读。两轮各抽查五张截图，游戏画面有变化，两块未被窗口覆盖的区域逐像素一致。整屏版和局部版分别观察到两次和一次 HDA 音频输出丢失，OpenAL 每次都重新打开了设备。测试盘、提取分区、录波和构建副本已回收约 8.31 GiB。 [验收与测量记录](evidence/xsk21-virgl-window-damage-20261205.json)

## VirGL 扫描输出与宿主显示对照（2026-12-05）

在可运行的 `a0411a17` / OpenXJ380 `cab714db` 上，用同一份 Mesa 26.2.7
小齿轮镜像对照宿主显示路径。14 个替换文件经过镜像只读回读，EFI 和根分区的
内核一致。宿主为 QEMU 10.2.1、KVM、1 毫秒 VirGL 围栏轮询模块及 WSLg
D3D12 的 RTX 5060 Laptop GPU。

| QEMU 宿主显示路径 | 小齿轮测试结果 |
| --- | --- |
| SDL2/X11 GLX | 四次完整通过。每次 141 个 GPU 窗口帧，CPU 回读为零；通过动画、缩放、并发原生 2D、退出和重启。 |
| SDL2/X11 EGL | 画面和小齿轮生命周期通过；来宾进入 ACPI 关机后 QEMU 超时。 |
| SDL2/Wayland EGL | 两次均完成 141 个来宾 GPU 窗口帧及应用退出，可见画面未核验。复跑收到 QMP `guest-shutdown`，QEMU 主线程随后在三次取样中等待 `dxgkio_wait_sync_object_cpu`，进程超时。 |
| GTK/X11 GL | 来宾渲染前，QEMU 因没有当前 GLX/EGL 上下文触发断言。 |

八次试跑的来宾盘均通过 `e2fsck -fn`。Wayland 的协议记录包含缓冲区提交和释放；
第一轮探针读到 QEMU 的并口控制台，关闭并口后复跑也没有取得合格的 GPU
画面样本。QMP 把复跑的关机问题定位到来宾关机之后的宿主退出阶段。

三个带时间戳的 GLX 试跑中，`SET_SCANOUT` 回执至下一条 `RESOURCE_FLUSH`
进入 QEMU 的中位间隔为 108–148 微秒。探针试跑配对了 362 次扫描输出，
其中 324 次落在保留的 SDL 调用范围内。其 `SDL_GL_SwapWindow` 中位耗时
为 2.340 毫秒、P95 为 6.461 毫秒，逐次占 QEMU 刷新处理耗时的比例中位数为
96.7%。两次请求把交换间隔设为 0 均返回 `-1`。这些数据量到的是调用耗时，
不能确认等待的是垂直同步，也没有测量 Minecraft 的帧率。

复算时对 QEMU 使用 `-msg timestamp=on` 并记录 `virtio_gpu_cmd_ctx_submit`、
`virtio_gpu_cmd_set_scanout`、`virtio_gpu_cmd_res_flush`、`virtio_gpu_fence_ctrl`
和 `virtio_gpu_fence_resp`。把来宾 `graphics-current.log` 与宿主追踪传给
`diagnostics/attribute_scanout.py`。如需 SDL 归因，用
`cc -O2 -fPIC -shared diagnostics/qemu_sdl_timing.c -o qemu_sdl_timing.so -ldl -pthread`
构建探针，仅在测试 QEMU 中加载，使用 `XJ380_QEMU_SDL_TIMING` 指定新的 CSV
路径，并把该 CSV 与实际 QEMU PID 传给分析器的 `--sdl-timing` 和
`--qemu-pid`。探针最多保存 16,384 次 SDL 调用；分析器把超出范围的样本计为
缺失。

后续 Minecraft 配对保留 SDL2/X11 GLX。来宾继续等 GPU 绘制完成及两条扫描
输出回执，切换输出槽时提交整屏刷新。测试盘、提取分区和临时二进制已清理。
[宿主对照与测量数据](evidence/xsk21-virgl-host-scanout-20261205.json)

## Minecraft 原生窗口扫描输出归因（2026-12-05）

用 `a0411a17` / OpenXJ380 `cab714db`、SDL2/X11 GLX 和同一个 1 毫秒宿主围栏模块运行原生 Wayland 演示。镜像回读的 94 个文件、存档和上一次合格的完成环优先样本一致。使用 `diagnostics/qemu_trace_window.py` 通过单独的私有 QMP socket，只在 F3 采样期间启用命令和围栏事件，并回读确认开关状态。

| 指标 | 首次采样 | 同机位复测 |
| --- | ---: | ---: |
| 60 秒 F3 中位数（FPS） | 17.5 | 16.5 |
| 完整的扫描输出序列 | 798 | 614 |
| 桌面绘制进入 QEMU 至刷新回执，中位数（毫秒） | 4.70 | 4.98 |
| `SET_SCANOUT` 回执至 `RESOURCE_FLUSH` 开始，中位数（微秒） | 106 | 106 |
| 游戏 ≥256 KiB 提交进入 QEMU 至回执，P95（毫秒） | 45.49 | 45.86 |
| 最长扫描输出回执间隔（毫秒） | 757.44 | 327.88 |
| 其中已追踪命令占用的时间（毫秒） | 114.58 | 49.84 |

两个窗口都取到了 20 个区块稳定的 F3 读数，也都遇到其他 QEMU，因此帧率不用于性能对照。大提交的较长耗时主要落在围栏创建后。追踪包含宿主处理与调度，且最长的输出间隔中大部分时间没有被已追踪命令覆盖。下一轮先用无追踪的配对判断来宾垂直同步是否影响帧节奏，再决定是否在来宾对齐提交完成和 Wayland 帧回调。

移动、正反双轴、存档读回、按钮音效和正常关机通过。10,524 个原生窗口帧经 GPU 呈现，CPU 回读为零。串口记录了 10 次 HDA 输出丢失，客户端重复初始化 OpenAL。只读 ext4 检查返回 0，测试盘、提取分区、录波和截图已回收约 3.98 GiB。

复算使用 `diagnostics/attribute_minecraft_scanout.py RUN_DIR`；首次样本另传 `--measurement RUN_DIR/contended-measurement/measurement.json`。本地保留 `minecraft-scanout.trace` 和采样报告，追踪摘要、镜像身份、采样条件和清理凭证见[验收记录](evidence/xsk21-virgl-minecraft-scanout-20261205.json)。

复算把相邻两次刷新回执之间的时间拆开。由前次回执到下一次桌面绘制进入 QEMU，累计占两段采样间隔的 92.8% 和 94.0%，该段中位数为 59.90 和 81.64 毫秒。期间观察到游戏提交，也有约 26 秒未被任何已追踪的围栏命令覆盖；这不能用来判断 GPU 空闲。两次 `SET_SCANOUT` 回执到 `RESOURCE_FLUSH` 开始的中位数均为 106 微秒，单独消除这个衔接间隔的收益有限，继续保留两个回执。

分别有 28.1% 和 50.7% 的相邻输出间隔包含至少两个窗口拷贝回执。追踪未标识输出实际采用了哪张窗口缓冲区，不能据此计数丢帧。来宾日志达到 4 MiB 上限，只覆盖两段中的 798/798 和 341/614 条输出；耗时差只统计按围栏号配对成功的条目。[输出节奏复算记录](evidence/xsk21-virgl-output-cadence-20261205.json)

同一个分析器按绘制围栏号，把整屏扫描输出和来宾的 `sheet frame` 记录配对。只接受帧号相邻、两条记录之间恰有一条 `VIRGL_OUTPUT`、无回退且直接呈现成功的整屏帧。配对结果位于 `guest_output_timings.full_scene_sheet_frames`。

| 指标 | 首次采样 | 同机位复测 |
| --- | ---: | ---: |
| 配对成功 / 完整扫描输出 | 784 / 798 | 328 / 614 |
| 最近一次损伤请求至开始合成，中位数 / P95（毫秒） | 23.05 / 66.69 | 21.40 / 75.54 |
| 帧内计时调用之外的时间，中位数 / P95（毫秒） | 37.31 / 98.76 | 59.33 / 144.74 |
| 每帧等待继续处理的非 CPU 让出次数，中位数 | 8 | 12 |

整屏路径的直接呈现 API 已计入合成耗时，计算余量时只扣一次。16.67 毫秒的节奏门槛约束新帧，已开始的帧继续处理时会先走续帧分支。现有日志无法区分 GPU 围栏何时就绪与工作线程何时恢复。若 VSync 对照后仍需追踪这一段，分别测量围栏就绪、工作线程恢复和下一次检查的时间，再决定是否调整轮询。[合成续帧复算记录](evidence/xsk21-virgl-sheet-continuation-20261205.json)

## Minecraft 来宾 VSync 对照

`integration-inputs/xsk21-minecraft-vsync-harness.patch` 在上述扫描输出测试的私有夹具中
更新 `stage_game.py`、`observe_ab.py` 和 `control_ab.py`。补丁已往返重放核对。
两轮沿用 `a0411a17` / OpenXJ380 `cab714db`、同一份存档和 SDL2/X11 GLX。关闭组只把私有
镜像中的 `enableVsync:true` 改成 `enableVsync:false`。启动前比对另外 93 个来宾文件并
确认宿主 VirGL 模块。停机后复查选项、存档和文件系统。两轮均关闭 QEMU 追踪。
启动器使用与合格样本摘要一致的 `native-launcher`，在私有镜像保留执行权限。

从已有 `owner.json` 和完成环基准记录的私有测试目录运行。`mesa_diagnostics` 指向本目录下的
`diagnostics`，`sealed_minecraft_reference` 指向含封存 `audio-options.txt` 和 `native-launcher`
的桌面参考目录：

```sh
PYTHONDONTWRITEBYTECODE=1 XJ380_VSYNC_REFERENCE="$sealed_minecraft_reference" \
    python3 "$mesa_diagnostics/run_vsync_pair.py" --admit-only
# 准入通过后，去掉 --admit-only 逐次运行两轮。
```

可用 `--vsync-on` 或 `--vsync-off` 单独运行一组。无参数时复用已验收的组并写出
`perf/vsync-pair.json`。两组按任意顺序运行，间隔须覆盖上一次来宾正常关机。

以 F3 回读确认 VSync 状态和 120 FPS 上限。窗口保持 854×480，视距 12，固定机位有
383 个稳定可见区块；60 秒内需要 20 次读数，且都没有待编译和待上传区块。其间定期检查
宿主。应用下文的 `xsk21-minecraft-wayland-vsync-harness.patch` 后，不合格窗口可在同一
来宾中重采最多两次，只使用最早的合格结果。开机前允许短时占用在 45 秒内结束，重采前
最多等 120 秒。看到 `.dontclean` 时停止。夹具应用顺序见下文。
`diagnostics/minecraft_vsync.py` 可离线复算配对。

| 同一机位的 60 秒采样 | VSync 开启 | VSync 关闭 |
| --- | ---: | ---: |
| F3 中位数（FPS） | 13.5 | 19 |
| F3 范围（FPS） | 9–18 | 14–20 |
| 全程 VirGL 窗口帧数 | 10,987 | 12,808 |

合格样本按先关闭后开启的顺序取得。每组四次宿主检查均通过，两组的移动、正反双轴转向、
存档读回、正常退出和关机及只读 ext4 检查通过。23,795 个窗口帧的 CPU 回读为零。
关闭组在已加载的世界里复测，先前同基线的开启组也测到过 19 FPS。单次对照相差
5.5 FPS，默认设置继续沿用封包版本。测试盘、提取分区、录波和截图合计回收 7.90 GiB。
[VSync 对照记录](evidence/xsk21-minecraft-vsync-20261205.json)

## 整屏合成围栏诊断

若无追踪的 VSync 对照仍解释不了帧间隔，可另跑整屏合成探针。它复用既有
`g2d_device_frame_timing`：分别累计每帧合成批次的队列时间、设备提交准备、
执行器观测到完成之前的时间、发布前整理，以及发布状态前到合成端读回的时间。
另记录合成线程在这些帧中的定时睡眠次数和总实耗。睡眠可能与围栏各阶段重叠，
设备区间也包含执行器轮询延迟，不能把两个量相加或当成 GPU 硬件时间。

在 `a0411a17` / OpenXJ380 `cab714db` 的临时重放树使用
`git apply --unidiff-zero` 应用 `patches/sheet-fence-observation-product.patch`，
再通过 `./ninja -f build.ninja out/graphics.sys` 构建私有模块。补丁沿用运行基线的队列、
睡眠与扫描输出回执规则，诊断日志上限为 8 MiB。模块保存为私有用例目录下的
`perf/sheet-fence-observation/graphics.sys`；如需重建，先核对构建产物和发行版本的 ABI，
再更新对应的诊断模块身份。私有用例须先重放前述 VSync、Wayland 帧暂存补丁，再用
`git apply --unidiff-zero` 应用 `integration-inputs/xsk21-minecraft-sheet-fence-harness.patch`。

```sh
PYTHONDONTWRITEBYTECODE=1 XJ380_VSYNC_REFERENCE="$sealed_minecraft_reference" \
    python3 "$mesa_diagnostics/run_vsync_pair.py" --sheet-fences
```

该轮沿用封存的 VSync 开启选项，只替换私有镜像的图形模块。通过摘要、串口 Build ID
和日志 boot ID 核对实际加载版本与同一次启动的记录。扫描输出分析器只统计有完整围栏
覆盖的整屏帧，结果位于 `guest_output_timings.full_scene_sheet_frames.device_fence_observation`。
这轮带追踪，帧率不用于对照。构建、队列夹具、日志分析和无落盘暂存预检已通过，
来宾测量待宿主空闲。[探针和验证记录](evidence/xsk21-virgl-sheet-fence-probe-20261205.json)

## 原生 Wayland 帧时间诊断

先做上述无追踪 VSync 配对。如果帧率上限仍未解释，另跑一轮来宾帧时间诊断。
在私有的 `a0411a17` 重放树应用 `patches/wayland-frame-timing-product.patch`，
并在 OpenXJ380 `cab714db` 应用 `patches/wayland-frame-timing-provider.patch`。
生成 Ninja 图后显式构建诊断版；普通 Wayland、X11、默认构建和镜像不包含探针。

```sh
./ninja -f build.ninja out/wayland-frame-timing.elf
cc -std=c11 -O2 -fPIC -shared -I /usr/include/drm \
    "$mesa_diagnostics/virgl_submit_timeline.c" -o out/libvirgl_submit_timeline.so -ldl
```

对私有夹具先重放 VSync 补丁，再应用
`integration-inputs/xsk21-minecraft-wayland-frames-harness.patch`。如果还要应用整屏围栏和封包验收补丁，
先应用这两份，最后用 `git apply --unidiff-zero` 应用
`integration-inputs/xsk21-minecraft-wayland-vsync-harness.patch`。
从该夹具逐次运行：

```sh
PYTHONDONTWRITEBYTECODE=1 XJ380_VSYNC_REFERENCE="$sealed_minecraft_reference" \
    python3 "$mesa_diagnostics/run_vsync_pair.py" --wayland-frames "$wayland_elf" "$submit_so"
PYTHONDONTWRITEBYTECODE=1 XJ380_VSYNC_REFERENCE="$sealed_minecraft_reference" \
    python3 "$mesa_diagnostics/run_vsync_pair.py" --wayland-frames-off "$wayland_elf" "$submit_so"
```

两轮都使用同一份 Wayland 程序、提交探针和测试启动器。关闭 VSync 的轮次沿用同一固定场景，
仅修改来宾选项 `enableVsync`。两轮均用 F3 确认实际设置及 120 FPS 上限，停机后读回选项。
Wayland 对首个匹配的 854×480 窗口逐帧记录新 GPU 捕获、原生窗口发布和 `wl_callback.done`
成功入队的时间。账本另外统计从发布结束到下一次捕获开始的间隔。
`diagnostics/attribute_wayland_frames.py RUN_DIR` 用同一窗口、PID、Java 提交及 QEMU 围栏匹配时钟，
并以宿主上的 GPU 捕获命令交叉核对覆盖率。对最长的发布间隔分别报告发布前各段和 Java 提交的重叠，
重叠用于定位调查范围。该轮带追踪，帧率不用于 VSync 配对。其他宿主任务同时运行时，仍需通过
场景、QEMU 身份、时钟和覆盖率检查才能保留时间线。

宿主验证覆盖零个、一个和两个回调、入队失败、发布失败，以及原有的 Wayland 协议回归。
这五项探针用例可由既有线协议夹具包含 `diagnostics/wayland_frame_hook_cases.inc` 后执行：
在夹具的 `main` 中调用 `frame_hook_cases()`，夹具与协议核心均用 `-DXJ380_WAYLAND_FRAME_TIMING=1` 编译。
普通 Wayland 和 X11 的受影响对象去除调试信息后与原源码构建逐字节一致。
最初三种模式离线运行暂存脚本，分别核对 94、94 和 95 项文件身份、同一份存档和 EFI 绑定；
另用小型 ext4 夹具核对启动器权限、陈旧账本拒绝和停机后提取。
见[离线核验记录](evidence/xsk21-minecraft-frame-preflight-20261205.json)。

Mesa 26.2.7 的 Wayland DRI2 路径关闭 VSync 后使用 `wl_display.sync`。为测量服务端何时响应，
在两份帧探针补丁之后，分别应用 `patches/wayland-sync-timing-product.patch` 和
`patches/wayland-sync-timing-provider.patch`。私有夹具最后应用
`integration-inputs/xsk21-minecraft-wayland-sync-harness.patch`。构建命令和启动参数沿用帧探针，
同步版本的结果目录名以 `wayland-sync-vsync-` 开头。

服务端记录分发请求、`done` 入队、套接字接受该事件最后一个字节的三个时间，以及对应的窗口帧号。
分析器按 PID 和流偏移核对账本，并报告每个长帧间隔中已发出的应答数和最后一个应答到下一次捕获的时间。
客户端何时收到并处理应答，需要客户端时间戳。

在重放树的根目录运行以下夹具。它向实际协议核心和输出队列注入短写和重试，并核对成功写入的字节边界：

```sh
clang++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -DXJ380_WAYLAND_SYNC_TIMING=1 -I user/wayland -I OpenXJ380/user/wayland \
    "$mesa_diagnostics/wayland_sync_timing_harness.cpp" OpenXJ380/user/wayland/server.cpp \
    -o out/wayland-sync-timing-harness
./out/wayland-sync-timing-harness
```

2026 年 12 月 5 日的关闭 VSync 诊断在同一固定场景配对了 1,036 个窗口帧和 2,072 次 Java 提交。
1,035 个帧间隔各记录到一次 `wl_display.sync`，所有应答均在下一次捕获前写入套接字。
`done` 从入队到套接字接受的中位数和 P95 分别是 0.031 和 0.045 毫秒。最长间隔为 402.83 毫秒，
其中 390.74 毫秒在套接字接受应答之后、下一次捕获之前。后续需测客户端处理应答的时间，并对齐
同一渲染线程的 EGL 交换和 DRM 等待。

四次宿主检查均发现另一台 QEMU，因此本轮帧率排除出对照。8,729 个窗口帧经 GPU 呈现，CPU 回读为零。
双轴输入、音效、存档读回、来宾关机和只读 ext4 检查均通过。[测量与复算记录](evidence/xsk21-minecraft-wayland-sync-20261205.json)

## Mesa 客户端同步回调归因

服务端账本已证明每帧的 `wl_display.sync` 应答进入套接字，但尚未说明 Java 渲染线程何时处理它。
继续在私有 Mesa 26.2.7 源树重放帧账本和同步账本补丁后，应用
`patches/wayland-sync-serial-product.patch`、
`patches/wayland-sync-serial-provider.patch` 和
`patches/mesa-wayland-client-timing.patch`。这组变更把 Wayland `done` 的序号贯穿服务端账本、
Mesa 回调和客户端 interposer；同一回调对象 ID 复用时仍可无歧义配对。Mesa 探针只改私有 EGL
Wayland 实现，普通 EGL、Wayland 与 X11 产品构建不启用它。

在已配置 Mesa 构建目录中重建探针库：

```sh
ninja -C "$mesa_build" src/egl/libEGL_mesa.so.0.0.0
cc -std=c11 -Wall -Wextra -Werror -O2 -fPIC -shared -I /usr/include/drm \
    -DXJ380_RENDER_THREAD_TRACE=1 -DXJ380_MESA_CLIENT_TIMING=1 \
    -DXJ380_MESA_WAYLAND_SYNC_SERIALS=1 \
    "$mesa_diagnostics/virgl_submit_timeline.c" -o out/libvirgl_submit_timeline.so -ldl
```

另外重建 `out/wayland-frame-timing.elf`，并将以上两个生成库与该 ELF 放进私有用例的
`perf/mesa-client-payloads`。给私有 Minecraft 夹具重放 VSync、Wayland 帧、Wayland 同步补丁后，
最后应用 `integration-inputs/xsk21-minecraft-mesa-client-harness.patch`。通过准入再运行关闭 VSync
的诊断轮：

```sh
PYTHONDONTWRITEBYTECODE=1 XJ380_VSYNC_REFERENCE="../mesa-minecraft-desktop.rBTvSX6L" \
    python3 "$mesa_diagnostics/run_vsync_pair.py" --mesa-client \
    "$wayland_elf" "$submit_so" "$mesa_egl_vendor_so"
```

分析器按 Wayland 客户端 PID、surface、Java 渲染 TID 及 `(callback ID, done serial)` 联结账本，
将长帧间隔拆成客户端回调、EGL 交换阶段、同一线程 DRM/VirGL 调用、Wayland 等待和采样器观测盲区。
旧版服务端账本仍可单独读取，但客户端归因必须使用带序号的 `XJ3WLSY2`。宿主夹具覆盖回调 ID
复用、跨 vCPU 回调早于服务端 send 返回、采样末帧应答和旧账本兼容。单测命令为：

```sh
PYTHONDONTWRITEBYTECODE=1 PYTHONPATH="$mesa_diagnostics" \
    python3 "$mesa_diagnostics/test_attribute_mesa_client.py"
```

2026 年 12 月 5 日的客户端账本说明，服务端接受应答到下一次 GPU 捕获之间最长的停顿，需要继续区分
Java 是否尚未处理同步回调，以及处理后是否迟迟没有开始下一次 EGL swap。当前分析器和四份补丁已在
私有树重放；客户端关联单测、串行号/短写协议夹具、旧账本复算和 EGL 动态依赖检查通过。此次环境
尚未通过 6 GiB 来宾的宿主准入门槛，因此没有启动新的 VM，也没有新帧率结论。

在包含串行号补丁的 Wayland 重放树中运行协议夹具：

```sh
clang++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -DXJ380_WAYLAND_SYNC_TIMING=1 -DXJ380_TEST_WAYLAND_SYNC_SERIAL=1 \
    -I "$product_source/user/wayland" -I "$provider_source/user/wayland" \
    "$mesa_diagnostics/wayland_sync_timing_harness.cpp" \
    "$provider_source/user/wayland/server.cpp" -o out/wayland-sync-serial-harness
ASAN_OPTIONS=detect_leaks=0 ./out/wayland-sync-serial-harness
```

## 补丁和依赖

在已经包含双方接口的兼容工作区中，上一轮按以下顺序构建并验证。文件摘要和两套构建的身份见 `manifest.json`。

1. `patches/joint-worktree-resolution.patch`
2. `patches/mesa-prime-capture.patch`
3. `patches/mesa-virgl-capture-reuse.patch`
4. `patches/mesa-virgl-capture-view-reuse.patch`

前 3 项组成对照组，第 4 项加入候选组。第 4 项依赖既有 VirGL 捕获和 render node、统一的 `GfxCapturedImage`、原生窗口 GPU 帧发布及配套的 OpenXJ380 render 文件和共享帧接口。当前 `adbbfd8a` 的干净树缺少这些改动。独立工作树中的直接应用检查已确认这个依赖。XSK2.1 合并后，先按路径核对已合入的接口及补丁，再重放剩余差异。`integration-inputs/mesa-render-node-input.patch` 是双方原联合评审树 `82469103` 对 render node 入口的补齐记录。工作区兼容补丁和干净评审树补丁的基线不同，顺序见原协商记录 `out/gpu-merge-coordination-20261204/from-mesa.md`。

第 4 项已独立编译，通过 25 项宿主回归。KVM/VirGL 的 Mesa 齿轮完成缩放、强制关闭后重启和并行原生 2D 更新，141 帧均由 GPU 呈现，QEMU 和只读 ext4 检查均返回 0。齿轮使用经实际进程映射核验的 1 ms 临时围栏模块。窗口捕获目的纹理的回收在各自的 VirGL 上下文完成。桌面合成纹理的所有权仍按 2D 协商记录核对。

## Minecraft 对照的接续点

迁移时保存了同一内核、X11、Wayland、Linux GUI 和两份 `graphics.sys` 的构建身份。下列是配对测试镜像的准备流程，运行结果见后文。

把 `stage_pair.py` 放到一个本轮专用的临时目录运行。目录中的 `tree` 指向完成配对构建的隔离源码目录。其 `out` 应有 `kernel.krl`、`linux-gui.elf`、`x11.elf`、`wayland.elf` 和 `out/xapi` 链接输入。将对照与候选的图形模块分别保存为临时目录内的 `reference-graphics.sys` 和 `candidate-graphics.sys`。准备器还需要该目录的 `owner.json`，其中 `case` 为临时目录的绝对路径，`purpose` 为 `Matched Minecraft VirGL capture-view trial`。脚本从 `XJ380_PAIR_PROJECT` 指向的原工作区读取冻结盘、原版存档和选项，并核对摘要。第一次准备时发现归档包含运行时的 `session.lock`，已在此脚本中排除，并核对其余 23 个存档文件。

将 `XJ380_PAIR_WORKTREE` 设为隔离工作树的绝对路径，镜像将写入该工作树的 `out/`。准备顺序为 `stage_pair.py common`、`stage_pair.py reference`，完成一组正常退出并清理镜像后再执行 `stage_pair.py candidate`。每组用相同的 KVM/VirGL 配置。确认固定位置与视角、区块加载稳定和来宾 GPU 呈现后再采样。随后实际移动、保存、关机并核对存档与只读 ext4。运行镜像、提取分区和构建产物都属于可重建的临时文件。

## 2026-12-04 的配对结果与复现

同一存档、854×480、同一机位，两组分别在可见的 383 个区块稳定后采样 90 秒。两组共有 6844 个窗口帧经 GPU 呈现，CPU 回读为零。两次均完成移动和双轴转向，停机存档的位置及朝向相同。Java、QEMU 和只读 ext4 检查均返回 0。

窗口捕获纹理的创建次数从 327 降到 0，完成的捕获围栏从 327 增至 503。对应的桌面合成纹理仍逐帧创建。F3 中位值为 4 和 5.5 FPS。基准采样期间宿主还在执行 Git 恢复快照相关工作，帧率数据按这两次运行记录。音频初始化失败，HD 520 实机和持续高帧率仍待验收。详细数据见 `evidence/paired-virgl-20261204/pair.json`。

主仓恢复提交 `eb452163` 和 OpenXJ380 恢复提交 `4f7e8d3a` 已另存。本轮编译实际采用的基准源码，在主仓恢复提交的基础上使用 `evidence/paired-virgl-20261204/outer-reference-from-recovery.patch` 复现。OpenXJ380 的 506 个编译相关输入与恢复提交逐字节一致。其余外部输入的摘要也列在 `tested-inputs.json` 中。复现候选时在基准之上应用 `patches/mesa-virgl-capture-view-reuse.patch`。两步顺序已在独立 Git 索引重放验证。基准复现补丁包含配对编译时使用的旧版 2D、Intel 和 NVIDIA 输入，合入 XSK2.1 时需保留该分支更新后的实现并逐路径核对。

## VirGL 桌面合成纹理复用

在上述捕获视图复用版本上重放 `patches/mesa-virgl-desktop-surface-reuse.patch`。把恢复树作为独立 Git 工作树使用。如果恢复树导出在另一个 Git 工作树的子目录，可将 `GIT_CEILING_DIRECTORIES` 设为恢复树的父目录。重放后校验源文件摘要。此轮重新核对了 1143 项主仓输入和 506 项 OpenXJ380 输入。三组启动镜像之间只有 `graphics.sys` 的内容不同。

缓存保留一张已退休的桌面合成纹理及其 VirGL 视图，DMA 后备空间上限为 8 MiB。新表面按原 G2D 规则完整覆盖或上传后才可读。首版运行时，启动期的 RGBA 纹理占用了缓存槽位，随后游戏的 BGRA 纹理仍逐帧创建。修正版在布局变化时退休旧槽位，内存不足时归还空闲后备，复位后按设备停止回执回收。原生窗口发布和设备只读捕获沿用已协商的接口。

同一来宾存档初始机位、渲染距离 12、原生 854×480 窗口下各采样 90 秒。三组 F3 中位值为 10、9 和 10 FPS。修正版将稳态 1280×768 合成纹理创建从 879 次降至 0 次，完成的原生窗口捕获围栏从 878 增至 922，第 95 百分位捕获间隔从 136.06 降至 127.05 毫秒。对照与候选均使用 KVM/VirGL 和同一份 1 毫秒围栏轮询诊断模块。修正版的 4670 个窗口帧全部由 GPU 呈现，CPU 回读为零，移动、双轴转向、正常关机及存档和 ext4 的只读核验通过。数据见 `evidence/desktop-surface-20261204.json`。

宿主通过“复位与所有权”和“扫描输出像素”回归。完整覆盖初始化也用同版 G2D 测试夹具核验。独立 capset 夹具在重放基线和候选中均缺少链接符号。音频初始化失败，HD 520 实机与持续高帧率待验收。

## DRM 异步提交对照（2026-12-05）

用上述桌面纹理复用版本作为同步基线。在重放树上应用 `evidence/drm-async-submit-20261205.patch` 得到实验内核。提交把命令副本和缓冲区引用交给现有 G2D 执行队列，输出 sync-file 在真实围栏完成后才就绪。FD 安装失败发生在队列接收之前。宿主的 DRM 等待和 sync-file 回归通过 ASan、UBSan 及泄漏检查。两份内核的 3387 个全局符号一致，图形模块、X11、Wayland 和 Linux GUI 使用同一份构建，每份镜像的 EFI 根绑定与实际启动内核分别核验。

Minecraft 1.20.4 + Java 17 原生 854×480 窗口在相同 KVM/VirGL 配置下进入同一存档。同步组在第 66 秒发生小幅位置漂移，两组采用漂移前可配对的前 60 秒。两组各有 20 次固定视角读数，均为 383 个可见区块，区块待编译和待上传计数均为 0。F3 中位数都是 11 FPS。同步组与异步组分别完成 639 和 535 次原生窗口捕获。捕获间隔 P95 从 125.00 升至 142.72 毫秒，P99 从 155.12 升至 423.73 毫秒。

异步组在 60 秒内观察到 1754 次资源释放和 554 次 80×1 资源创建，同步组分别为 3 次和 0 次。异步组最长的 3.19 秒捕获间隔包含 465 次资源释放、466 次上下文解绑与 45 次 80×1 资源创建，其中单个设备围栏回复的最长等待为 43.01 毫秒。本轮证据把长停顿定位到资源操作密集的区间。改动保留为隔离实验，同步提交仍是当前基线。

两次均验证了移动、双轴转向、存档读回、正常关机和只读 ext4 检查。异步组 6322 个窗口帧全部由 GPU 呈现，CPU 回读为零。详细结果见 `evidence/drm-async-submit-20261205.json`。

## 同步渲染围栏唤醒（2026-12-05）

从桌面纹理复用后的同步版本重放 `patches/mesa-external-fence-completion.patch`。外部渲染任务发布终止状态后，在队列持有围栏引用期间唤醒等待的调用方。非执行器线程通过内核 futex 等待。等待端先读通知字再读任务状态，覆盖注册前完成的竞态。中断或内存分配失败时沿用有界轮询。

两组核对了同一套 1649 项源输入，差异集中在三个 G2D 私有源文件。图形模块及 X11、Wayland、Linux GUI 逐字节一致，内核的 294 个模块导出匹配。两次启动分别核验根分区内核和 EFI 启动绑定。两组均使用 KVM/VirGL、WSLg D3D12 和 1 ms 围栏轮询诊断模块。

| 同一机位的 60 秒样本 | 基准 | 完成唤醒 |
| --- | ---: | ---: |
| F3 中位数（FPS） | 11 | 12 |
| 原生窗口捕获完成（次/秒） | 10.87 | 12.00 |
| 捕获间隔 P95（毫秒） | 126.26 | 118.09 |
| 捕获间隔 P99（毫秒） | 152.24 | 145.99 |
| 最长捕获间隔（毫秒） | 346.99 | 372.03 |

Minecraft 1.20.4 与 Java 17 使用同一存档、854×480 原生窗口及渲染距离 12。两组均在 383 个可见区块的同一机位采样，验证了移动、双轴转向、存档读回和来宾主动关机。候选组 5268 个窗口帧均经 GPU 呈现，CPU 回读为零。两组音频初始化失败，持续高帧率和 HD 520 实机待验收。候选保存在此隔离分支，单次对照中捕获速率提高且最大捕获间隔增加。

宿主通过围栏注册竞态、多等待者、取消、超时和分配失败回归，以及 Mesa 等待与 sync-file 检查。sync-file 夹具副本补了现有 PRIME 查询的模拟入口。恢复树的完整 2D 队列夹具引用缺少的 `G2DDriverDisplayOps3`，基准和候选的这项回归均受该接口差异阻断。实验数据见 `evidence/external-fence-wake-20261205.json`，压缩追踪和复现夹具保存在本工作树的 `out/mesa-external-fence-20261205`。

## VirtIO GPU 控制队列 MSI-X 对照（2026-12-05）

以同步渲染围栏唤醒版本为轮询基准，重放 `evidence/virtio-queue-irq-20261205.patch` 得到中断候选。内核提供一个启动周期内有效的中断和通知字。VirGL 控制队列验证 MSI-X 向量映射后开启完成通知。等待端先读通知代次，再读 used ring，以约定的 100 微秒间隔回查。回复长度及围栏仍由原路径核对。复位先屏蔽该向量，确认设备停止后回收 DMA。[VirtIO 1.2 PCI 传输规范](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html)

两组核验了 1649 项源输入，来宾镜像中的改动限于内核、对应 EFI 启动绑定及图形模块。两组均在 KVM/VirGL 和 WSLg D3D12 上使用同一份 1 ms 宿主围栏诊断模块。Minecraft 1.20.4 与 Java 17 使用同一存档、854×480 窗口、渲染距离 12，在 383 个可见区块的同一机位各采样 60 秒。

| 观测 | 轮询基准 | MSI-X |
| --- | ---: | ---: |
| F3 中位数（FPS） | 13 | 11 |
| 原生窗口捕获（次/秒） | 12.72 | 10.92 |
| 捕获间隔 P95（毫秒） | 109.71 | 123.99 |
| 捕获间隔 P99（毫秒） | 121.02 | 161.99 |
| 最长捕获间隔（毫秒） | 152.98 | 188.29 |

MSI-X 组关闭游戏时记录到 53,757 次通知等待，其中 29,721 次观察到通知代次推进。这些计数覆盖整轮运行。以最慢 5% 的捕获区间分别计时，Java 渲染提交到宿主围栏回复的重叠时间中位数为 51.28 与 50.42 毫秒，区间内其余时间的中位数为 64.67 与 95.41 毫秒。两组 Java 大于等于 256 KiB 提交的围栏 P95 约为 41 毫秒。数据支持接着核对提交和呈现之间的等待。中断候选保留为隔离实验，运行基线继续使用轮询。

两组分别有 6150 和 6240 个窗口帧经过 GPU，CPU 回读为零。两组完成移动、双轴转向、存档和正常关机，来宾只读 ext4 核验通过。VirtIO 宿主夹具通过 ASan、UBSan 和泄漏检查，覆盖了取消向量屏蔽失败、提前及漏通知、带期限等待和失败复位。音频初始化失败，HD 520 实机和持续高帧率待验收。

封存盘的准备输入包含同时支持 Wayland 和 X11 的 GLFW 3.4.0。原生 Wayland 服务源码定义了 `xdg_wm_base`、`zwp_linux_dmabuf_v1`、`wl_drm`、相对指针和指针约束。实际 GLFW/EGL 直连尚待运行验证。详细结果见 `evidence/virtio-queue-irq-20261205.json`，压缩追踪保存在本工作树的 `out/mesa-virtio-irq-20261205`。

## Minecraft 原生 Wayland EGL（2026-12-05）

在同步围栏唤醒的轮询基准上重放下列补丁。OpenXJ380 补丁在子仓根目录应用，其余在主仓根目录应用。

1. `patches/openxj380-wayland-dmabuf-feedback.patch` 加入 linux-dmabuf v4 默认和每表面反馈，保留 v1–v3 绑定。
2. `patches/mesa-wayland-dmabuf-feedback.patch` 将真实 render node 设备号和每次请求独立的格式表 FD 交给协议服务。
3. `patches/mesa-wayland-opaque-capture.patch` 接收相同通道顺序下的 ARGB→XRGB 和 ABGR→XBGR 视图。内核在完成的私有捕获中应用不透明语义。输入格式、围栏、所有权和限额仍由原接口验证。
4. `patches/minecraft-wayland-client.patch` 增加启动器的 Wayland 后端选项及来宾验收参数。
5. `patches/minecraft-wayland-runtime.patch` 在 LWJGL 镜像阶段安装已锁定的 Wayland 游标、libxkbcommon 和 Compose 数据，并验证动态加载依赖。

原封存盘的 Mesa 26.2.7 在旧 Wayland 服务上用 `fd=-1` 创建 DRI screen。补齐 [DMA-BUF v4 反馈](https://raw.githubusercontent.com/wayland-mirror/wayland-protocols/main/stable/linux-dmabuf/linux-dmabuf-v1.xml) 后，同一套 Mesa 经现有的 PCI 设备发现打开 `/dev/dri/renderD128`，Wayland 和 GBM 均初始化 EGL 1.5。原版 GLFW 还需要 libX11 的 Compose 数据。在通过 Compose 初始化之后，首张 854×480 缓冲区实测为 XRGB 声明与 ARGB 存储，兼容视图补丁使这张帧通过 PRIME 导入及私有 GPU 捕获。

原版 Minecraft 1.20.4 + Java 17 Demo 直连 XJ380 Wayland，在原生窗口进入世界。X11 对照使用同一内核、图形模块、窗口服务、存档和选项，两张启动盘的来宾文件差异限于测试协调器。

| 固定机位，60 秒各 20 次 F3 读数 | X11/GLX | Wayland/EGL |
| --- | ---: | ---: |
| F3 中位数（FPS） | 12.5 | 12 |
| 每秒窗口捕获完成 | 12.23 | 11.60 |
| 捕获间隔 P95（毫秒） | 113.95 | 137.49 |
| Java 渲染提交围栏 P95（毫秒） | 37.13 | 38.51 |

X11 对照为 383 个可见区块，Wayland 为 372–383。两组采样的区块编译和上传队列均为空。全程 X11 的 5315 帧与 Wayland 的 7644 帧经 GPU 呈现，CPU 回读均为零。两组的相对鼠标输入 +32/+24 得到朝向 +4.8°/+3.6°。存档读回确认 Z 从 71.30 移到 83.70、高度增加 1，并保存同一朝向。Java 与 QEMU 正常退出，来宾主动关机，只读 ext4 检查通过。配对证据见 `evidence/wayland-native-20261205.json`。

验收使用 KVM/VirGL、WSLg D3D12 和经进程映射验证的 1 毫秒宿主围栏诊断模块。OpenAL 仍无法打开设备。来宾日志记录了缺少 `timerfd_create` 和 `timerfd_settime`，GLFW 提示指针回移不可用。完整登录客户端和 HD 520 实机仍待验证。默认启动器使用 X11/GLX。Wayland 候选的原版 GLFW 后端可以用 `MINECRAFT_CLIENT_BACKEND=wayland` 选择，来宾准备器对应参数为 `--client-backend wayland`。

宿主通过 Wayland 协议线序、格式表 FD、相对指针、PRIME 捕获 FD、像素格式、来宾启动器和镜像配置回归。LWJGL 实际在独立根目录完成 stage 和 verify，共 82 个锁定文件、64 个 ELF 依赖对象。完整 2D 队列夹具仍受恢复树缺少 `G2DDriverDisplayOps3` 限制。

## Mesa GL 线程与 VirGL 提交缓冲区（2026-12-05）

上轮原生 Wayland 稳态样本中，Java 的 VirGL 上下文在 60 秒内完成 695 次至少 256 KiB 的提交，接近原始缓冲区容量 260 KiB。分段追踪显示，宿主收到这类提交到创建围栏的中位时间为 2.85 毫秒，创建围栏到回复的中位时间为 35.89 毫秒，累计 18.41 秒。该样本完成 696 次原生窗口捕获。

用 `mesa_glthread=true` 运行的来宾完成了同场景采样、游戏操作和存档核验。Mesa 26.2.7 的 `src/mesa/main/glthread.c` 仅在驱动允许映射缓冲区在执行期间保持映射时初始化 GL 线程，`src/gallium/drivers/virgl/virgl_screen.c` 对本驱动将该能力置零。环境变量试跑没有激活 GL 线程，所得帧率只用于观察同场景波动。

两组从同一份 Mesa 26.2.7 源码使用相同的 VirGL、softpipe、X11 与 Wayland 配置构建 `libgallium-26.2.7.so`。在 Mesa 源码根目录应用 `evidence/virgl-command-buffer-20261205.patch` 可重建候选。改动将 VirGL 的命令缓冲区从 260 KiB 提高到 516 KiB，单条命令的协议长度限制仍然适用。两个库的 103 个动态导出、SONAME 与动态依赖一致。两张启动盘的来宾文件差异限于这个共享库。两组保留相同的原生窗口、内核及 1 毫秒宿主诊断模块。

| 固定机位，60 秒各 20 次 F3 读数 | 260 KiB | 516 KiB |
| --- | ---: | ---: |
| F3 中位数（FPS） | 11 | 11.5 |
| 原生窗口捕获（次/秒） | 10.83 | 11.45 |
| 捕获间隔 P95（毫秒） | 142.99 | 125.48 |
| 捕获间隔 P99（毫秒） | 338.03 | 160.59 |
| 每次窗口捕获对应的 Java 提交数 | 3.00 | 2.00 |
| 每次窗口捕获对应的提交到围栏创建时间（毫秒） | 9.61 | 16.66 |
| 每次窗口捕获对应的围栏创建到回复时间（毫秒） | 28.93 | 22.35 |

候选的 686 次提交超过旧容量，稳态最大提交为 447608 字节。按捕获次数归一化后，Java 提交的两段宿主耗时之和为 38.54 与 39.01 毫秒。候选的捕获尾部间隔缩短。候选最长的 741 毫秒区间里，第一条 Java 提交在第 647 毫秒才到宿主。两组的帧率仍处于同一量级，当前运行基线继续使用原来的 Mesa。构建身份、事件口径和配对结果保存在 `evidence/virgl-command-buffer-20261205.json`。

参考组 9726 帧及候选组 9146 帧均经 GPU 呈现，CPU 回读为零。两组都完成了角色移动和双轴视角验证，存档保存了新位置及正向的 +4.8°/+3.6° 视角。Java 与 QEMU 正常退出，来宾主动关机，只读 ext4 检查返回 0。两组的 OpenAL 设备初始化均失败。采样在 KVM/VirGL 和 WSLg D3D12 上进行，HD 520 实机与完整登录客户端仍待验收。试跑镜像、根分区提取和共用模板均已清理。

## Minecraft 原生 Wayland 提交时序与初始堆（2026-12-05）

同一来宾内核、原版 Mesa、Wayland 与 Minecraft 1.20.4 + Java 17 构成对照。Serial GC 和 1024 MiB 最大堆保持一致，启动器只把初始堆从 128 MiB 改为 1024 MiB。两组从同一冻结盘和同一存档分别启动，在 854×480、渲染距离 12 的同一机位预热至少 90 秒，各采样 60 秒。

用 `diagnostics/virgl_submit_timeline.c` 构建测试专用共享库。将库加入来宾 Java 进程的 `LD_PRELOAD`，并以 `XJ380_VIRGL_SUBMIT_TIMELINE` 指定未存在的输出文件。探针只记录成功的 VirtIO GPU 提交 ioctl，将进入和返回的单调时钟、线程号及字节数缓存到进程退出。HotSpot 异步日志记录堆容量、GC 暂停和安全点。两组使用相同诊断配置。GC CPU 日志会触发来宾尚未实现的 Linux `times`，本节帧率用于配对诊断。[Java 17 统一日志](https://docs.oracle.com/en/java/javase/17/docs/specs/man/java.html#xlog-output-mode)

`diagnostics/attribute_submit_gaps.py` 输入一次已停止的来宾结果目录。它使用 `world-and-performance.json`、`measurement.json` 所对应的采样区间、`virtio-resource.trace`、`virgl-submit.bin` 与 `vm-gc.log`。用八条连续命令的字节数和时间顺序匹配 Java ioctl 与 QEMU 事件。精确的事件先后约束允许时，进一步把 ioctl 时长拆成宿主接收前、宿主处理和回复，以及来宾返回前三段。

| 60 秒固定机位采样 | 初始堆 128 MiB | 初始堆 1024 MiB |
| --- | ---: | ---: |
| F3 中位数（FPS） | 12 | 11 |
| 原生窗口捕获（次/秒） | 12.00 | 11.35 |
| 捕获间隔 P95（毫秒） | 139.02 | 123.00 |
| 捕获间隔 P99（毫秒） | 187.75 | 162.91 |
| 最长捕获间隔（毫秒） | 507.99 | 544.44 |
| Java 安全点累计（毫秒） | 573.66 | 343.12 |
| GC 暂停累计（毫秒） | 397.95 | 210.62 |

两组分别配对了 2160/2160 和 2043/2043 次 Java 渲染提交。基准组 36.07 秒的 ioctl 时间中，5.41 秒在宿主收到提交之前，6.16 秒在收到提交到创建围栏之间，19.27 秒在等待围栏回复，5.23 秒在宿主回复到来宾返回之间。固定堆组相应为 5.24、6.77、18.57 和 5.00 秒。两个时钟可行偏移区间的宽度分别为 0.231 和 0.202 毫秒。

两个最长窗口间隔里，Java 提交 ioctl 分别占约 69 和 64 毫秒，与安全点重合约 0.8 和 2.3 毫秒。基准组可见区块为 369–376，固定堆组为 383。固定堆缩短了这轮的累计 GC 暂停和 P95 捕获间隔，F3 中位数也下降，本地保留 128 MiB 默认初始堆。最慢帧的其余时间仍需测量其他系统调用、游戏线程和 Wayland 交换缓冲区的等待。

基准组 9643 帧和固定堆组 9813 帧全部经 GPU 呈现，CPU 回读为零。两组均完成角色移动、正向双轴视角、存档读回和来宾关机。Java、QEMU 和只读 ext4 检查均返回 0。OpenAL 初始化仍失败。完整时序与配对证据见 `evidence/wayland-submit-heap-20261205.json`。两份临时测试盘和根分区提取均已清理。

## VirGL 渲染命令的 DMA 暂存（2026-12-05）

在原生 Wayland 的已验收基线上重放 `patches/virgl-render-submit-dma.patch`，用项目 Ninja 入口构建 `out/graphics.sys`。同步 render node 直接把提交头与已复制的命令写入 VirtIO 请求描述符对应的 DMA 内存。控制队列最多保留一块 512 KiB 的空闲渲染提交缓冲区。在途请求由各自槽位持有，取回使用环条目后才可复用。正常分配受压时让出空闲缓存，复位失败时由原有规则保护在途缓冲区。2D、光标、控制请求、围栏与三阶段资源创建沿用现有协议。[VirtIO 1.2 §2.7.8 使用环](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html)

两份图形模块的 5 个动态导出和 217 个导入一致。VirGL 宿主专项用例通过 ASan、UBSan 及泄漏检查，覆盖命令头与负载、回执区清零、分配拒绝后继续提交、两个描述符、收取后复用以及失败复位后保留 DMA。完整 GPU 宿主套件在恢复基线上有两个 Intel 设备夹具缺少既有 G2D 完成通知替身，基准源码复现了同样的链接错误。

两份来宾盘只有 `graphics.sys` 内容不同。Minecraft 1.20.4 + Java 17 使用同一存档、854×480 原生 Wayland 窗口、渲染距离 12 和同一个宿主 GPU。两次预热至少 90 秒后，在 383 个可见区块的同一机位各采样 60 秒。两组区块编译和上传队列均为空。基准和候选分别完整配对 2621 与 2358 次提交，全部在暂存复用的容量范围内。候选控制队列在整轮运行中复用 12448 次。

| 固定机位 | 原暂存 | 直接写入可复用 DMA |
| --- | ---: | ---: |
| F3 中位数（FPS） | 14.5 | 13.0 |
| 原生窗口捕获（次/秒） | 14.55 | 13.12 |
| 捕获间隔 P95（毫秒） | 124.74 | 123.68 |
| 捕获间隔 P99（毫秒） | 156.87 | 176.99 |
| ioctl 进入至宿主收到提交，中位数（毫秒） | 2.125 | 1.996 |
| ioctl 进入至宿主收到提交，平均值（毫秒） | 2.986 | 3.012 |
| ioctl 进入至宿主收到提交，P95（毫秒） | 7.884 | 8.462 |
| 宿主回复至 ioctl 返回，P95（毫秒） | 5.125 | 5.823 |

直接写入省掉了中间命令包，复用计数验证了连续 DMA 分配的减少。单轮对照的提交前平均延迟接近，F3 中位数和窗口捕获频率下降，现有运行基线继续使用原方案。两组的 8228 与 8242 个窗口帧均经 GPU 呈现，窗口 CPU 回读为零。移动、正向双轴视角、存档读回、Java 退出、来宾主动关机和只读 ext4 检查均通过。OpenAL 初始化仍失败。临时测试盘和分区提取已回收。详细数据见 `evidence/virgl-render-submit-dma-20261205.json`。

## VirGL 渲染回复轮询（2026-12-05）

在原生 Wayland 基线上重放 `patches/virgl-render-reply-wait.patch`，用项目 Ninja 入口生成两份 `out/graphics.sys`。基准将 `kRenderStatusIntervalNs` 设为 0，每轮读取 PCI 设备状态。候选只对 render node 的同步 `0x207` 命令先查 used ring，在未完成时按 8 毫秒间隔查状态，并在收取回执或判定超时前查状态。请求通知、定时休眠、围栏匹配和复位后回收 DMA 遵循原有规则。该补丁与已记录的 DMA 暂存和 MSI-X 实验独立重放。[VirtIO 1.2 设备状态和使用环](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html)

两组使用同一 Mesa、内核、854×480 原生 Wayland 窗口、渲染距离 12 和 KVM/VirGL 宿主配置。首轮采样因玩家位置漂移而排除。两份测试存档副本均去掉四份实体区域文件并关掉生物生成、失眠、昼夜和天气循环，保留相同地形、角色和机位。两次正式采样各 60 秒，20 次 F3 读数均为 383 个可见区块，区块编译与上传队列均为空。两份盘的来宾文件内容差异限于 `graphics.sys`。

| 同一机位 | 每轮查状态 | used ring 优先 |
| --- | ---: | ---: |
| 每次渲染等待的平均 PCI 状态读取 | 3.16 | 1.39 |
| 宿主回复至 Java ioctl 返回 P95（毫秒） | 5.50 | 3.33 |
| F3 中位数（FPS） | 22.0 | 22.5 |
| 原生窗口捕获（次/秒） | 21.23 | 23.55 |
| 捕获间隔 P95（毫秒） | 86.24 | 82.94 |
| 最长捕获间隔（毫秒） | 149.17 | 346.31 |

两组用提交字节数序列和时间顺序配对了 2546 与 2827 次 Java 提交。候选最长的 346.31 毫秒捕获间隔内，渲染提交 ioctl 只占 27.51 毫秒，JVM 安全点重叠为零。单次配对观察到回复延迟降低、捕获频率提高和最长间隔增大，候选作为隔离实验保存。

`diagnostics/attribute_reply_phases.py` 把模块 TSC 时序与 QEMU 围栏号及 Java ioctl 记录配对。QEMU 事件在发布 used ring 前记录宿主回复。每 32 条记录一次的探针与帧内交替提交重合，两组分别取得 79 和 89 条小于 256 KiB 的分段样本。该样本中，最终 PCI 状态读取耗时的 P95 从 7.568 降到 0.019 毫秒，包含来宾调度及宿主处理的重叠时间。读取结束到取回回执的 P95 都是约 0.003 毫秒。收取结束到 Java 返回的 P95 为 0.880 与 0.391 毫秒，包含回执发布和线程恢复等工作。

两组的 7966 与 9459 个窗口帧全部经 GPU 呈现，CPU 回读为零。移动、正向双轴转向、存档读回、来宾关机及只读 ext4 检查均通过。宿主 VirtIO 队列、设备复位和 VirGL 能力集回归通过 ASan、UBSan 及泄漏检查。OpenAL 初始化、完整登录客户端及 HD 520 实机性能待验收。证据见 `evidence/virgl-render-reply-wait-20261205.json`。

## Minecraft 渲染线程长帧追踪（2026-12-05）

上一轮 346 毫秒的窗口间隔中，相邻两次 Java 渲染提交相隔约 194 毫秒。本轮在原版同步图形模块上启用诊断库的 `XJ380_RENDER_THREAD_TRACE` 模式，以 `XJ380_RENDER_THREAD_TIMELINE` 输出渲染线程的提交、CPU 记账、Wayland 分发及其他 DRM 等待。最初版本逐次记录调用，在预热结束前达到容量。初始记录内有 52,160 次成功返回的 `DRM_IOCTL_VIRTGPU_WAIT`，总耗时 4.79 秒。

复跑保留所有渲染提交及 Wayland 分发。其他 DRM 与 poll 使用 TSC 计时，保留约 250 微秒以上的调用。用提交前后的单调时钟对齐 TSC，锚点误差 P95 为 0.013 毫秒。宿主夹具验证了 Wayland 局部加载与重载、短调用过滤、嵌套等待计时和原有提交记录格式。复跑在相同的 383 区块场景采集 60 秒，记录 26,650 条时序，完整配对 1667 次 Java 提交。诊断组 F3 中位数为 13.5 FPS。

复跑最慢的一次窗口捕获间隔为 638.996 毫秒。编号 45947 的提交在内核停留 628.402 毫秒，其中从宿主回复到 Java 返回占 573.524 毫秒。后续原生窗口捕获在该回复后 3.578 毫秒开始、4.953 毫秒完成。两项工作由同一 G2D 执行器串行处理，捕获开始时前一项提交的执行器完成状态已经发布。这段捕获间隔中的 Wayland 分发耗时为 0.005 毫秒。

宿主 vCPU 计数覆盖上述返回等待中的 524.853 毫秒。两个 vCPU 分别运行 506.857 和 499.268 毫秒，四个 vCPU 的运行队列等待增量合计约 0.087 毫秒。Java 渲染线程在整条 ioctl 中的来宾 CPU 记账为 0.375 毫秒。证据将这次长帧定位到执行器完成发布后的来宾返回路径，仍需核对目标任务被置为可运行、实际获调度及同步文件发布的先后。本轮最大提交间隙为 50.437 毫秒，10 个至少 30 毫秒的提交间隙合计 383.998 毫秒，其中来宾 CPU 记账 78.573 毫秒。[Linux 任务调度计数定义](https://www.kernel.org/doc/html/latest/scheduler/sched-stats.html#proc-pid-schedstat)

复跑的 8298 个窗口帧全部经 GPU 呈现。移动、双轴输入、存档读回、来宾关机及只读 ext4 检查均通过。以 `diagnostics/attribute_render_thread.py` 读取停止来宾的记录目录可重算结果。数据见 `evidence/minecraft-render-thread-20261205.json`。

## 渲染完成与调用方恢复对照（2026-12-05）

从原生 Wayland 基线重放 `patches/mesa-kernel-completion-trace.patch`，并在 OpenXJ380 根目录重放 `patches/openxj380-futex-observation.patch`，构建诊断内核。记录区覆盖渲染文件锁、执行器接收、后端返回、完成发布、futex 等待与唤醒、sync-file 发布及 ioctl 返回。每条记录归属固定槽位，采样结束后由 QEMU 读取专用记录区。用 `diagnostics/attribute_kernel_completion.py` 将记录与 Java ioctl 和宿主围栏按上下文、线程、字节数及时间配对。

用于全量构建检查的临时重放树恢复了固定版本的浏览器、XPhoton 和 StardustUI 源码。桌面目标使用 `a26a4858` 的版本，匹配该诊断基线的 Paint ABI。全量构建通过，诊断内核与试跑内核的 SHA-256 一致。

两组使用同一份诊断内核、Minecraft 1.20.4 + Java 17 和控制了生物生成的同一存档。候选重放 `patches/virgl-render-reply-wait.patch`，在同步 render-node 提交等待中优先读完成环。两组来宾文件内容唯一差异为 `graphics.sys`，完成环方案维持其他控制队列及 2D 发布接口。两组都在 383 个可见区块的同一机位采样 60 秒并取得 20 次 F3 读数。

| 同一机位 | 基准 | 完成环优先 |
| --- | ---: | ---: |
| 宿主回复至来宾发布完成 P95（毫秒） | 9.88 | 4.65 |
| 发布完成至调用线程恢复 P95（毫秒） | 0.264 | 0.265 |
| sync-file 发布 P95（毫秒） | 0.076 | 0.075 |
| F3 中位数（FPS） | 14 | 16 |
| 原生窗口捕获（次/秒） | 14.02 | 16.92 |
| 原生窗口捕获间隔 P95（毫秒） | 128.16 | 117.17 |
| 最长窗口捕获间隔（毫秒） | 203.89 | 200.93 |

两组分别完整配对 1682 和 2030 次提交，全部观察到 futex 等待者被唤醒到可运行状态。基准最慢一次在 QEMU 回复后经 121.545 毫秒才发布完成，发布后约 0.217 毫秒恢复。候选这一段的最大值为 42.656 毫秒。候选最慢的 Java 返回来自另一段，编号 40613 的提交在宿主回复约 0.198 毫秒后发布完成，唤醒请求用时 0.008 毫秒，随后经过约 162.363 毫秒才恢复。另一个长尾因此可继续定位到来宾可运行等待者的调度。

两组分别有 8318 和 9693 个窗口帧经 GPU 呈现。移动、双轴鼠标、存档读回、正常关机和只读 ext4 检查均通过。宿主通过调度等待、futex 唤醒、Mesa 渲染桥接、sync-file 生命周期、VirtIO DMA 队列和 VirGL 能力集回归。诊断数据见 `evidence/virgl-kernel-completion-20261205.json`。候选保留在 Mesa 隔离分支。持续高帧率、OpenAL、完整登录和 HD 520 实机待验收。

## 渲染线程调度时序（2026-12-05）

在上述完成时序基线上重放 `patches/render-scheduler-observation.patch`。从主仓根目录应用该补丁，它包含 OpenXJ380 的诊断代码及两项宿主夹具的源码提取适配。图形模块重放完成环优先的 `patches/virgl-render-reply-wait.patch`。本次记录四个来宾 CPU 的调度中断入口、选取及返回，以及每个被观测渲染等待者的入队位置和重调度请求。测试盘的 EFI 分区使用去除调试信息的内核，实际加载的 ELF 段逐字节核对一致。

同一原生 854×480 Wayland 窗口在 383 个可见区块的固定机位采样 60 秒，F3 中位数为 21 FPS，窗口捕获频率为每秒 20.7 次。稳态 2484 次渲染唤醒均配对到调度交接。最慢的 41411 号围栏在完成发布约 0.010 毫秒后进入重调度中断，随后八次选取的任务都具有较早的虚拟截止时间。此等待者的虚拟运行时间在这八次选取中均高于队列均值。在约 23.834 毫秒后选中该线程，调度中断退出后约 0.001 毫秒恢复 futex 等待。

最后 30 秒预热中，37015 号围栏的完成发布到等待恢复耗时 268.110 毫秒，其中 267.808 毫秒位于发出请求到目标 CPU 进入重调度中断之间。线程随后在约 0.3 毫秒内恢复。该时刻的宿主 vCPU 时序待补测。两个长尾发生在不同阶段，单次稳态帧率用于记录本次运行。

8834 个窗口帧均经 GPU 呈现。移动、双轴鼠标、存档读回、正常关机及只读 ext4 检查通过。五项调度回归、两项 futex 回归及重放树全量构建通过。采样结束后由 QEMU 暂停来宾并读出两份记录，`diagnostics/attribute_render_schedule.py` 可从保留的压缩记录重算。数据及磁盘身份见 `evidence/minecraft-render-scheduler-20261205.json`。

## 无栅栏中间提交提前返回（2026-12-05）

在原生 Wayland 基线上，两组图形模块均重放 `patches/virgl-render-reply-wait.patch`。候选内核重放 `patches/mesa-unfenced-submit.patch`。每个 render node 文件最多保留一笔已经排队的无栅栏提交，命令副本由执行器持有。下一次提交、传输、等待或最终关闭使用现有完成栅栏收取结果。带输入或输出栅栏的提交沿用同步完成协议。

两组来宾文件仅 `system/kernel.krl` 内容不同，3726 个全局符号的名称和类型一致。Minecraft 1.20.4 + Java 17 在同一 854×480 窗口、机位和 383 个可见区块下各采样 60 秒。客户端探针记录实际 ioctl 标志，`diagnostics/attribute_unfenced_exec.py` 依据命令长度序列逐条配对，并用显式栅栏提交校准时钟。

| 固定机位指标 | 同步基准 | 提前返回 |
| --- | ---: | ---: |
| 无栅栏 ioctl 中位耗时（毫秒） | 18.974 | 0.081 |
| 无栅栏提交宿主请求至回复中位耗时（毫秒） | 13.281 | 38.206 |
| 无栅栏 ioctl 返回至下一次带栅栏调用中位间隔（毫秒） | 4.761 | 53.948 |
| 每秒原生窗口捕获 | 21.10 | 14.40 |
| F3 中位数（FPS） | 20.5 | 15 |

两组的 2530 和 1729 条提交均完整配对。候选的 865 条无栅栏提交全部早于宿主回复返回。样本内接续的 864 次带栅栏调用均在前一条宿主回复后开始。宿主资源创建从 36 次增至 853 次，其中 851 次为游戏渲染上下文的 2592×1×1 缓冲区。提前返回缩短了单次 ioctl，整机帧率下降。同步提交继续作为运行基线，候选保留为隔离实验。

9009 和 8513 个原生窗口帧均经 GPU 呈现，两组通过移动、双轴鼠标、存档读回、正常关机及只读 ext4 检查。宿主提交、sync-file、资源退役及 PRIME 回归通过 ASan、UBSan 和泄漏检查。隔离重放树的全量构建通过，内核与实际启动构建一致。详细结果见 `evidence/minecraft-unfenced-submit-20261205.json`。

## Minecraft 原生 Wayland 音频（2026-12-05）

`audio/oss_xaudio.c` 将原版 OpenAL 的 OSS 播放请求转到 XJ380 XAudio。启动器只在 Minecraft
客户端目录同时具备共享库与配置时启用。客户端原有的 OpenAL 驱动与配置环境变量可以覆盖默认值。
桥接使用内核的共享播放设备，按设备能力协商采样率和片段大小，传递部分写入及设备丢失状态。
运行时使用原版的 Java、LWJGL 和 Minecraft 文件。

在含 Minecraft 1.20.4 启动器及 XAudio ABI 的集成树上，先重放原生 Wayland 客户端补丁，
再重放 `patches/minecraft-xaudio-playback.patch`。在 Linux x86-64 构建机上使用下列命令
生成桥接库。用 `-idirafter` 读取 XAudio ABI，保留 glibc 的标准头文件搜索顺序。

```sh
audio_source=integration/mesa-minecraft-virgl/audio
mkdir -p out/minecraft-xaudio
clang -std=c11 -O2 -Wall -Wextra -Werror -fPIC -shared -pthread \
    -idirafter include -Wl,--no-undefined -Wl,-soname,libxj380_oss.so \
    -o out/minecraft-xaudio/libxj380_oss.so "$audio_source/oss_xaudio.c" -ldl
```

对已由 `tools/minecraft_client_runtime.py stage` 准备的镜像根目录，设置 `guest_root`
为该目录，再安装两份运行文件。

```sh
: "${guest_root:?Set guest_root to the prepared image root}"
audio_profile="$guest_root/usr/share/minecraft-client/1.20.4/xj380-audio"
install -D -m 0644 out/minecraft-xaudio/libxj380_oss.so "$audio_profile/libxj380_oss.so"
install -D -m 0644 "$audio_source/alsoft.conf" "$audio_profile/alsoft.conf"
```

QEMU 可用 `ich9-intel-hda` 与 `hda-output` 验证来宾音频。指定 WAV 宿主后端并使用
48 kHz 双声道 S16，正常关闭来宾后用 `python3` 运行 `audio/check_capture.py`，参数为 WAV 路径和
同一版客户端的 `minecraft/sounds/random/click.ogg` 资源文件。分析器使用宿主的
`libsndfile.so.1` 解码资源并核对原始 SHA-1，支持左右声道存在音量、滤波和短采样偏移的情况。

隔离盘沿用现有同步渲染内核、图形模块和 Wayland 服务。Minecraft 1.20.4 + Java 17
进入 854×480 的原生 Wayland 窗口，OpenAL 打开 `OSS Default`。HDA 录下 48 kHz 双声道
PCM。匹配到进入试玩和继续游戏的两次按钮音效，左声道与原版资源的相关系数均约为
0.996。已用静默、单声道和右声道无关音调检查匹配器。桥接库通过打开、局部写入、轮询、
设备丢失及关闭的宿主回归和 ASan、UBSan、泄漏检查。

游戏加载和存档时各记录到一次 HDA DMA 停顿，分别约 184 和 176 毫秒。OpenAL 两次
都重新打开了设备。固定机位的 60 秒采样中 F3 中位数为 17 FPS，7979 个来宾窗口帧
均经 GPU 呈现，CPU 回读为 0。移动、正向双轴视角、存档读回、来宾关机和只读 ext4
检查通过。连续音频、完整登录、持续高帧率和 Intel HD 520 实机仍待验收。测试盘、
提取分区和录波已清理，核对数据见 `evidence/minecraft-wayland-audio-20261205.json`。

## 从普通桌面启动原生 Wayland 客户端（2026-12-05）

在原生 Wayland 客户端及音频启动器补丁之后重放
`patches/minecraft-desktop-wayland.patch`。普通 Minecraft 快捷方式经生产桌面的
`.desktop` 处理程序进入 `linux-gui.elf`。Linux GUI 确认私有 Wayland 服务可连接后，
将会话类型、运行目录和显示名传给客户端。Minecraft 启动器用这组信息选择 GLFW Wayland
平台。显式的 `MINECRAFT_CLIENT_BACKEND=x11` 仍可选择 X11。

首轮用文件类型检测查找套接字，来宾实际选择了 X11。XJ380 的 Unix `bind` 在内核套接字
命名空间登记地址，目录里没有对应文件节点。修正版直接使用 Linux GUI 已核对的会话信息。
启动器的 13 项宿主回归通过，覆盖会话默认值、显式 X11、HOME 和原有 Java 参数传递。

两次试跑从封存的普通桌面盘分别构建，使用同一生产登录、桌面、快捷方式、同步渲染内核、
Wayland 和 X11 服务。90 个已核对的来宾文件只有 Minecraft 启动器不同。两次均通过界面
登录、双击原快捷方式、确认可见授权，再从原版标题进入同一试玩存档。

| 同机位的 60 秒采样 | X11 | 原生 Wayland |
| --- | ---: | ---: |
| F3 中位数（FPS） | 12 | 16 |
| 每秒窗口 GPU 捕获 | 12.12 | 16.45 |
| 捕获间隔 P95（毫秒） | 128.20 | 121.72 |

两次均为 854×480 窗口、渲染距离 12、383 个稳定可见区块。实际游戏 F3 显示
VirGL 通过 WSLg D3D12 使用 RTX 5060 Laptop GPU。Wayland 一轮的 8771 个窗口帧
全部由 GPU 呈现，CPU 回读为零。移动、双轴转向、普通用户目录中的存档读回、
Java 正常退出及桌面关机均通过。Wayland 录波匹配到四次原版按钮音效，串口
未记录 HDA DMA 丢失。来宾存档日志从开始保存世界到各维度保存完成约 73 秒。

两份试跑盘、提取分区和录波已清理，释放约 7.89 GiB。证据见
`evidence/minecraft-desktop-wayland-20261205.json`。完整登录客户端、持续高帧率及
Intel HD 520 实机仍待验收。

## 原生 Wayland 套接字等待与存盘追踪（2026-12-05）

`patches/wayland-socket-readiness-wait.patch` 将原生 Wayland 空闲时的定时等待改为
套接字就绪等待。监听器和活动客户端等待可读，只有存在待发送数据的客户端等待可写。
原生窗口回调由 4 毫秒超时继续检查。已有的单请求分发和最多 16 轮后让出调度的机制
仍在。补丁的宿主夹具在已应用 Wayland/X11 分发回归的重放树上运行。

两份普通桌面来宾在固定机位、854×480、渲染距离 12、383 个可见区块下各测 60 秒。
核对的 90 个来宾文件只有 `wayland.elf` 的内容不同。两份来宾的 X11 服务、Mesa、
内核、图形模块和启动器均为同一构建。两个窗口服务目标均构建通过。宿主回归覆盖缓冲
与套接字持续可读、输出背压、等待失败回退、输入公平性、原生发布及 Wayland 协议。

| 指标 | 定时等待 | 套接字就绪等待 |
| --- | ---: | ---: |
| F3 中位数（FPS） | 17 | 16 |
| 每秒窗口 GPU 捕获 | 16.65 | 15.88 |
| 捕获间隔 P95（毫秒） | 119.71 | 120.18 |
| 捕获间隔 P99（毫秒） | 139.91 | 134.66 |
| 游戏渲染提交到宿主围栏回复的中位数（毫秒） | 9.78 | 8.32 |

定时等待继续作为运行基线，套接字就绪等待保留在隔离分支。两次均使用 QEMU 的
`ide_bus_exec_cmd` 追踪系统盘。固定机位的 60 秒内分别记录 2128 和 2237 次 ATA
刷盘。从点击保存到回标题分别用时 107.7 和 91.9 秒，记录 20081 和 19549 次刷盘。
候选盘在基准保存阶段准备，保存耗时按各次观察记录。ATA 计数包含来宾整块系统盘的
活动。基准 ext4 的 `WriteSession::pwrite` 在写入日志位置、清空将使用的提交块、
写入日志数据、发布提交块和写入检查点时各执行一次持久化屏障。
可用 `diagnostics/measure_ata_commands.py` 读取
已停机的验收目录和保留的压缩追踪，复算两个时间窗口的命令计数。

两次共 20522 个窗口帧由 GPU 呈现，CPU 回读为零。移动、双轴转向、原版音效录波、
用户存档读回、来宾关机和只读 ext4 检查均通过。候选两次遇到 HDA DMA 丢失，
OpenAL 均重新打开了设备。试跑盘、录波、提取分区和构建副本已清理，释放约
8.35 GiB。证据见 `evidence/minecraft-wayland-socket-wait-20261205.json`。

## ext4 双槽日志与 Minecraft 保存（2026-12-05）

基于 OpenXJ380 的 `282b840` 延迟清理路径，重放
`patches/openxj380-ext4-journal-slot-rotation.patch`。日志空间可容纳两笔最大事务时，
新事务先把完整日志和零终止块写入另一个槽位，然后在同一次刷盘中持久化日志位置和
提交记录，最后刷盘持久化原位置的数据。任一发布写入单独落盘时，恢复保留已完成的
上一笔事务。槽位不足时走原五次刷盘路径，发布使用既有 JBD2 字段。
[Linux JBD2 磁盘格式](https://docs.kernel.org/filesystems/ext4/journal.html)

内核补丁在 OpenXJ380 根目录重放，配套的
`patches/ext4-journal-slot-rotation-tests.patch` 在 XJ380 根目录重放。两份补丁均在
`XSK2.1@e29db13f` 及其 OpenXJ380 检出上通过 `git apply --check`。
候选内核通过 ext4 源码清单检查及 `./ninja -f build.ninja out/kernel.krl`。
17 项日志测试与 6 项原生 ext4 写入测试通过。宿主回归覆盖长短事务、序号回绕、
写入和刷盘失败、2520 个双槽掉电状态，其中 72 个测试了提交和日志位置的独立
持久化组合。1、2、4 KiB 三种块大小和校验版本 0、2、3 均用原生恢复及
`e2fsck` 验证了第二槽回放，空间受限的夹具逐笔校验五次刷盘。

另在 `e29db13f` 与其固定子仓提交的源码副本里重放两份补丁。
`./ninja all` 和 `./ninja vdisk` 完成，离线核验了原生镜像中的内核、登录与桌面、
Wayland、X11、图形模块和配置文档。原生镜像在 AHCI 来宾中通过 EFI 内核绑定、
ext4 挂载和登录程序启动检查。

两张测试盘都在基准运行前准备完成。90 个来宾文件中只有 `system/kernel.krl`
不同，EFI 启动记录分别绑定各自内核。两轮均用 KVM/VirGL、WSLg D3D12 和 NVIDIA
RTX 5060 Laptop GPU，从普通桌面打开 Minecraft 1.20.4 + Java 17 Demo。在
854×480、渲染距离 12、383 个可见区块的机位各测 60 秒。

| 指标 | 单槽基准 | 双槽候选 |
| --- | ---: | ---: |
| 固定机位 F3 中位数（FPS） | 16 | 16 |
| 窗口捕获间隔 P99（毫秒） | 135.47 | 168.57 |
| 固定机位 ATA 刷盘 | 2292 | 1149 |
| 保存至回标题 ATA 刷盘 | 18977 | 11373 |
| 保存至回标题 ATA 写命令 | 26852 | 30567 |
| 保存至回标题（秒） | 89.755 | 69.656 |

ATA 命令统计覆盖来宾整块系统盘。单次配对中，保存阶段刷盘减少 40.1%，写命令
增加 13.8%，用时缩短 22.4%。两组累计 16728 帧经 GPU 呈现，CPU 捕获回读为
零。两轮都通过移动、双轴视角、保存关机、普通用户存档读回和 `e2fsck -fn`。
两轮录波均匹配原版按钮音效。候选记录到五次 HDA DMA 丢失，OpenAL 每次重新打开
设备。测试盘、录波、提取分区和构建副本已清理，释放约 9.86 GiB。配对数据见
`evidence/minecraft-ext4-journal-slot-rotation-20261205.json`。

## VirGL 窗口捕获源绑定复用（2026-12-05）

在已经验收的原生 Wayland、PRIME 捕获和 VirGL 视图复用源码上重放
`patches/virgl-capture-source-bindings.patch`。图形模块在私有捕获上下文保留最近
四个源资源的绑定，源资源继续由原有 render node 和 PRIME 生命周期管理。第一次绑定、
淘汰、资源退休和实际 GPU 拷贝都等待对应的 VirtIO 完成回执。执行器在全局 UNREF
前确认私有解绑。设备复位明确完成后清除绑定表，导出的窗口图像继续使用私有拷贝。
[VirtIO GPU 命令与围栏](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html)

用项目 Ninja 分别构建基准和候选的 `graphics.sys`，确认 217 个导入和 5 个导出一致。
两张盘在基准启动前准备完毕，90 个核对文件中只有 `system/mod/graphics.sys`
不同，EFI 启动绑定相同。
VirtIO 宿主夹具覆盖重复捕获、容量淘汰、两条退休入口、错误回执及复位后释放。
PRIME 生命周期、捕获 FD、渲染等待与图像捕获回归通过。`./ninja -f build.ninja kmods`
通过。旧恢复树的图像捕获夹具使用宿主轮询替身，并跳过该树缺少的联合显示 ABI 用例。
从 `XSK2.1@e29db13f` 接入时需先接好 PRIME 捕获与 VirGL 视图复用。

两轮从普通桌面启动 Minecraft 1.20.4 + Java 17 Demo，在同一原生 Wayland
854×480 窗口、渲染距离 12 和 383 个可见区块下各测 60 秒。QEMU 宿主加载同一份
1 毫秒围栏轮询模块和拷贝探针。可把 `diagnostics/virgl_capture_packets.c`
编译成链接 `libvirglrenderer.so.1` 的共享库，通过 `LD_PRELOAD` 加载到测试
QEMU，以 `XJ380_CAPTURE_PACKET_TRACE` 指定 `virgl-capture-packets.log`。
`diagnostics/measure_capture_bindings.py` 在停机后的运行目录中按源 ID 和时序
配对拷贝命令、VirtIO 围栏、私有解绑及资源退休。

| 同机位的 60 秒样本 | 基准 | 复用绑定 |
| --- | ---: | ---: |
| F3 中位数（FPS） | 16 | 16 |
| 窗口拷贝围栏完成数 | 925 | 955 |
| 游戏源私有绑定、解绑 | 925、925 | 0、0 |
| 拷贝完成间隔 P95（毫秒） | 120.13 | 120.69 |
| 拷贝完成间隔 P99（毫秒） | 147.83 | 150.53 |
| 点击保存至回标题（秒） | 87.54 | 174.62 |

候选运行期间两张游戏缓冲区各绑定、解绑一次。两轮累计 23345 个窗口帧全走 GPU，
CPU 回读为零。移动、双轴视角、存档读回、来宾关机及 `e2fsck -fn` 均通过。
两轮录波各匹配两次原版按钮音效，分别观察到两次和四次 HDA DMA 丢失并恢复。
两轮保存阶段分别记录 19161 和 20798 次系统盘刷盘。基准最长的 3.29 秒
拷贝间隔内，游戏提交至宿主回复的重叠约 82.89 毫秒，同时有 60 次资源创建及 407
次 ATA 刷盘。以上帧率和耗时来自一次配对运行。候选保存在隔离分支。

测试盘、录波、根分区和构建副本已清理，释放约 8.38 GiB。数据见
`evidence/minecraft-virgl-capture-bindings-20261205.json`。
## 从新镜像安装 Minecraft 客户端

在已接入原生 Wayland/VirGL 运行基线的检出中，启用客户端配置：

```sh
IMAGE_PACKAGE_MANAGER=none IMAGE_MINECRAFT_CLIENT17=1 ./ninja prepare
IMAGE_MINECRAFT_CLIENT17=1 ./ninja vdisk
```

`prepare` 下载并检查固定的 Linux x86-64 缓存。用同一环境下的 `BF_DIR` 复用已有的
软件包和游戏缓存；`JDK_CACHEDIR` 可另外指向已有 JDK 归档。暂存只读取缓存。
普通磁盘镜像和安装器的系统内容使用同一个暂存入口。客户端只支持 ext4 系统分区，
默认镜像和原服务端选项 `IMAGE_MINECRAFT17` 的行为不变。

启动来宾后，在文件管理器打开 `/apps/minecraft-demo17.desktop` 可体验原版 Demo；
`/apps/minecraft-client17.desktop` 是完整版入口，需要已认证的会话。镜像不带账号、
存档或测试机位。启动器自动选择已建立的原生 Wayland 会话；需要测试 X11 时可显式设置
`MINECRAFT_CLIENT_BACKEND=x11`。配置使用已验收的 Mesa 26.2.7 和 LWJGL 3.3.2，
并装入 Java 17 与 OpenAL 的 XAudio 播放适配器。镜像打包与 GPU 实机验收分别记录。

已从空暂存根构建 ext4 镜像和安装器 PAK2 系统包，使用已有系统构建产物，
无须旧游戏盘。校验了 3,845 个原版文件，其中 3,790 个为资产对象；与合格
Wayland 样本比对的 73 项来宾运行时文件一致。磁盘 EFI 内核绑定、只读
`e2fsck`、两种格式的启动器权限和 VirGL 驱动链接都通过读回，26 项客户端
宿主测试通过。本轮未启动新的来宾。
[验证记录](evidence/minecraft-client-profile-20261205.json)

## GPU 模块拆分后的客户端镜像（2026-12-05）

本地分支 `codex/xsk21-minecraft-gpu-profile` 的 `f260c5ed` 基于拆分会话的
`3be639e6`，固定 OpenXJ380 `4a16f090` 和共享 GPU `9dd4d0ba`。它重放
客户端打包改动，沿用拆分版本的模块暂存和加载路径。图形驱动、窗口 Paint、
捕获所有权接口和 VirtIO 命令未改。

按上一节命令可重建。用全新暂存目录、已有的拆分构建产物和固定软件包缓存，
生成 2242 MiB 的 ext4 镜像。暂存校验 3845 个原版文件；成品盘读回 21 项，
其中包含两个图形模块、内核、Wayland 和 X11、Mesa、Java 17 和客户端入口。
GPU 驱动别名、EFI 与内核绑定、只读 ext4 检查和 26 项客户端宿主回归通过。
试验分区、镜像和源码副本已回收，可核对释放至少 3.56 GiB。

这份记录只覆盖离线封包。随后用下面的全新镜像流程验证首次注册、原生窗口、
进入世界、输入、存档和主动关机。该流程与 `a0411a17` 的 VSync 对照分开。
[拆分候选离线记录](evidence/xsk21-minecraft-gpu-profile-20261205.json)

## Minecraft 全新镜像启动验收

在私有 Minecraft 用例中接续前述 VSync、Wayland 和合成围栏夹具补丁。
从 Mesa 工作树根目录依次应用以下补丁，`owned_case_rel` 为私有用例相对于该工作树的路径：

```sh
git apply --directory="$owned_case_rel" integration/mesa-minecraft-virgl/integration-inputs/xsk21-minecraft-packaged-harness.patch
git apply --unidiff-zero --directory="$owned_case_rel" integration/mesa-minecraft-virgl/integration-inputs/xsk21-minecraft-wayland-vsync-harness.patch
git apply --unidiff-zero --directory="$owned_case_rel" integration/mesa-minecraft-virgl/integration-inputs/xsk21-minecraft-java-exit-harness.patch
git apply --unidiff-zero --directory="$owned_case_rel" integration/mesa-minecraft-virgl/integration-inputs/xsk21-minecraft-failed-boot-harness.patch
git apply --directory="$owned_case_rel" integration/mesa-minecraft-virgl/integration-inputs/xsk21-minecraft-accessibility-harness.patch
git apply --directory="$owned_case_rel" integration/mesa-minecraft-virgl/integration-inputs/xsk21-minecraft-power-menu-harness.patch
git apply --directory="$owned_case_rel" integration/mesa-minecraft-virgl/integration-inputs/xsk21-minecraft-host-admission-harness.patch
```

进入私有用例目录检查准入：

```sh
PYTHONDONTWRITEBYTECODE=1 python3 "$mesa_diagnostics/run_packaged_demo.py" --admit-only
```

通过后在独立的 `f260c5ed` 检出用项目 `./ninja vdisk` 生成镜像，沿用上节的客户端、
ext4 和缓存选项，将 `VDISK_IMAGE` 指向私有用例的 `packaged-demo.img`，并为
`VDISK_ROOT` 指定同一私有用例下一个空的暂存目录。用例内的生产镜像仅供这次试跑。
从私有用例目录运行：

```sh
PYTHONDONTWRITEBYTECODE=1 python3 "$mesa_diagnostics/run_packaged_demo.py"
```

脚本核对空账户目录、EFI 与 ext4 的内核绑定、拆分驱动及 21 项原封包摘要，并在打开
KVM 前再次检查宿主。加 `--preflight` 可只验磁盘。来宾通过生产注册界面创建临时
账户，再从 Dock 的文件管理器打开 `/apps/minecraft-demo17.desktop`；串口须确认
同一入口，应用日志须确认原生 Wayland。拆分候选有 24 个 `/apps` 条目；验收读取
磁盘目录顺序，将文件管理器滚到底并确认滚动条位置，再打开最后一行。游戏使用它自己
生成的新世界。先核对首次启动的 Minecraft 无障碍欢迎文字及同一画面上的 Continue
按钮，再等 Demo 标题。进入世界后核对移动、鼠标正反双轴、停止后的玩家位置和视角，
及窗口帧全走 GPU 且没有 CPU 回读。通过桌面菜单关机后做只读 ext4 检查。
验收器核对关机菜单的三行文字，允许半透明菜单下方留有文件管理器。
脚本在来宾停止后回收测试盘、分区提取、录波和多数截图。
新世界的结果不计入 VSync 帧率对照。

已用已有的首次注册画面、普通登录和 Dock 截图核验界面识别；以小型 GPT/ext4
镜像核对 EFI 绑定，并验证会拒绝预置账户和错误的 GPU 模块。停机审计用上一次游玩的
记录复放：从 `level.dat` 取玩家 UUID，再读对应的 `playerdata` 文件核对最终机位，
因为 `level.dat` 可能仍保留旧的位置。[启动验收预检](evidence/xsk21-minecraft-packaged-preflight-20261205.json)

原 `f260c5ed` 成品通过首次注册、文件管理器入口、Linux GUI 接管及原生 Wayland
启动。Java 在标题前以状态码 1 退出。停机后从普通用户的应用日志定位到 LWJGL
初始化 jemalloc 时的异常；该轮没有进入矩阵验收中的游玩和主动关机步骤。

封包固定的 OpenXJ380 缺少恢复提交 `4f7e8d3a` 中的普通文件映射引用修复。
在拆分候选上只移植这部分：映射持有文件引用，直到最后一个映射释放。
拆分、继承和移动保留引用，进程彻底退出后回收；有限的引用操作在 VFS 锁内，
最后一次关闭在锁外。显卡与内存文件的专用映射沿用原有管理。
用 `patches/openxj380-mapped-file-lifetime.patch` 更新 OpenXJ380，
用 `patches/xsk21-mapped-file-lifetime.patch` 更新外层头文件和宿主测试。
在拆分候选的独立源码树用 `./ninja -f build.ninja out/kernel.krl` 构建内核。
映射和动态库生命周期宿主检查通过；旧页表测试夹具缺少 `PTE_SHARED_FRAME` 声明，
没有通过。两份补丁也在 `XSK2.1@01c8edf4` 及其 OpenXJ380 `a2bf644c` 的文件副本上
通过应用检查，该组合未构建或启动。复打包验收向运行器传入替换内核的 `--kernel-sha256`，
同时保持其余 20 项摘要与拆分候选一致。

替换内核的第一次试跑显示了原版无障碍欢迎页，日志中已加载纹理图集，并提交了
854×480 的原生 Wayland GPU 帧。旧验收器没处理这一步，等待标题超时。
用这次实际画面验证了欢迎文字与按钮的配对检测，并确认普通标题、Dock 和缺少按钮的
画面不会触发点击。该轮在欢迎页停止，不能计为游玩或正常关机通过。

`codex/xsk21-minecraft-packaged-boot` 保存主仓 `ee39932e` 和 OpenXJ380 `6d725701`。
全新 ext4 镜像通过首次注册、文件管理器双击、无障碍欢迎页和 Demo 标题，
进入游戏新建的世界。854×480 原生 Wayland 窗口全程 13,409 帧走 VirGL，
CPU 回读为零。移动和跳跃通过，鼠标正向计数 `+32/+24` 使视角改变
`+4.8°/+3.6°`，反向得到 `−4.8°/−3.6°`。游戏保存后返回标题并正常退出，
读回的 `playerdata` 机位与画面一致。QEMU 收到来宾主动关机事件，QEMU 和
只读 ext4 检查均返回 0。OpenAL 成功打开 OSS 输出。

验收使用 KVM、VirGL 和 WSLg 的 RTX 5060 Laptop GPU。测试盘、录波和分区副本
已回收 3.30 GiB，另回收约 397 MiB 的临时构建文件。正式账户登录、固定场景高帧率、
HD 520 实机和 Vulkan 仍待验收。
[封包游玩验收记录](evidence/xsk21-minecraft-packaged-demo-20261205.json)
