# Mesa 与 Minecraft 隔离分支

此分支保存 VirGL 捕获纹理与着色器视图复用的候选补丁，以及 Minecraft 1.20.4 + Java 17 对照测试的准备工作。分支从共享 XSK2.1 的 `adbbfd8a` 建立。双方正在集成的图形、窗口和内核依赖以 XSK2.1 合并结果为准。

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
