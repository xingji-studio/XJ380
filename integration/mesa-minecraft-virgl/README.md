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

本轮已完成同一内核、X11、Wayland、Linux GUI 和两份 `graphics.sys` 的构建及身份核对。Minecraft 两组均待启动。诊断版以前完成过正常进世界、存档与退出，稳定场景的 F3 为 6–8 FPS。新补丁对帧率的影响、音频和 i5-6300U / HD 520 实机验收仍待完成。

把 `stage_pair.py` 放到一个本轮专用的临时目录运行。目录中的 `tree` 指向完成配对构建的隔离源码目录。其 `out` 应有 `kernel.krl`、`linux-gui.elf`、`x11.elf`、`wayland.elf` 和 `out/xapi` 链接输入。将对照与候选的图形模块分别保存为临时目录内的 `reference-graphics.sys` 和 `candidate-graphics.sys`。准备器还需要该目录的 `owner.json`，其中 `case` 为临时目录的绝对路径，`purpose` 为 `Matched Minecraft VirGL capture-view trial`。脚本从 `XJ380_PAIR_PROJECT` 指向的原工作区读取冻结盘、原版存档和选项，并核对摘要。第一次准备时发现归档包含运行时的 `session.lock`，已在此脚本中排除，并核对其余 23 个存档文件。

将 `XJ380_PAIR_WORKTREE` 设为隔离工作树的绝对路径，镜像将写入该工作树的 `out/`。准备顺序为 `stage_pair.py common`、`stage_pair.py reference`，完成一组正常退出并清理镜像后再执行 `stage_pair.py candidate`。每组用相同的 KVM/VirGL 配置。确认固定位置与视角、区块加载稳定和来宾 GPU 呈现后再采样。随后实际移动、保存、关机并核对存档与只读 ext4。运行镜像、提取分区和构建产物都属于可重建的临时文件。
