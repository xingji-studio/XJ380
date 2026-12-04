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
