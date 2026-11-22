# 图形性能诊断

针对 i5-6300U 内屏 1920×1080 打开全屏窗口、大面积刷新约 350 ms 的反馈，先测量各阶段，
再决定优化位置。此版本加入诊断，不代表已经降低实机延迟；Haswell 暂无实机测试设备。

## 实机操作

使用本轮标准 `./ninja installer.iso` 产生的 `XJ380-installer.iso` 安装，正常登录后在文件管理器
打开 `/apps/gfxperf/gfxperf.elf`。程序默认自动测试八次全屏画面切换，完成后显示统计表。
首次访问诊断设备时若出现权限窗口，请批准；拒绝后可按 F 重试。权限窗口不在采样范围内。
请拍下完整结果窗口，同时说明是否仍有明显的逐屏刷新、残影、花屏或输入停顿。

结果窗口支持按键重复测试：

| 按键 | 用例 |
| --- | --- |
| F | 八次全屏画面切换，包含不透明背景和含 alpha 的彩条 |
| O | 正常创建、绘制、关闭五次 640×400 窗口 |
| M | 正常窗口沿两点之间移动四次，使用既有窗口位置动画接口 |
| D | 记录 15 秒手动操作；请拖动测试窗口并移动鼠标 |

固定移动检查合成/显示路径，手动拖动另外覆盖真实鼠标输入。两者不是同一个性能指标。
测试过程中不输出逐帧日志；结束后统一写入调试框及 `/tmp/gfxperf-full.txt`、
`gfxperf-open.txt`、`gfxperf-move.txt` 或 `gfxperf-drag.txt`。同一用例再次运行会覆盖其日志。
`/tmp` 是运行时目录，重启前保留需要的结果。窗口标题为“图形性能测试 GFXPERF”。

CPU 对照使用同一套二进制，在 `/config/graphics/backend.conf` 写入 `cpu` 后重启；
`auto` 尝试原生显卡。修改该配置不能热切换驱动。比较时保持分辨率、显示器、供电和用例相同。
结果 PCI ID 仅标识设备；实际设备命令数、初始化及自测日志用于确认执行路径。
Intel 实机仍需记录 BCS/RCS 自测、首个 native frame 和 composition 日志。

## 统计含义

| 阶段 | 范围 |
| --- | --- |
| app-call | 产品图形系统调用的处理时间，含进入绘图/窗口生命周期门的等待；不含用户态计算 |
| snapshot | 图层尺寸计划、存储准备、生命周期门等待和私有像素捕获，含重试 |
| compose-wall | 一个损伤矩形从准备快照到合成完成；异步返回 PENDING 的间隔也包含在内 |
| source-copy | 将私有源快照比较/复制进 managed Surface，含容量复用及读写租约 |
| queue-submit | `g2d_submit_frame` 的入队调用 |
| render-fence | 提交前到完成被调用方观察到，含提交、队列等待、设备执行和调度间隔 |
| cpu-checkpoint | 完成后的 CPU 读租约以及向 legacy canvas 复制损伤区域 |
| cpu-publish | legacy canvas 向 fbdev 内核页的矩形复制及格式转换 |
| fbdev-copy | 桌面 fbdev 内核页发布到输出目标，包含该路径的 overlay 更新 |
| display-mirror | 输出目标 CPU mirror 向 managed 显示 Surface 的复制 |
| present-fence | 显示入队前到完成被 worker 观察到，含上传及显示回调 |
| intel-upload | Intel 原生 Surface 上传，含 idle、行复制和缓存同步 |
| intel-download | Intel 原生矩形回读，含 idle、缓存同步和行复制 |
| intel-cache-sync | 既有 `clflush`/`mfence` 范围和耗时；本次没有改变缓存策略 |
| intel-present | Intel 显示回调，含 idle、验证、scanout 复制及翻页确认 |
| intel-scanout-copy | 编码、提交、等待 BCS 将画面复制到 scanout，首用缓冲含初始化复制 |
| intel-flip | 切换 primary plane 并等待现有 live 地址确认 |

所有时间都是单调时钟测得的**经过时间**，可能包含调度和等待。父子阶段互相包含，
不能把各行相加作为一帧耗时。Fence 不是 GPU timestamp，也不代表像素发光时刻或输入到画面延迟。
本工具没有新增 vblank/presentation timestamp 协议，不能将 API 返回当作实际刷新率。

每行记录完成次数、平均/最大毫秒、直方图 P95 上界、KiB、失败/未完成次数。P95 桶的
上界是 0.25、0.5、1、2、4、8、16、32、64、128、256 ms，溢出显示 `>256`，并非精确分位数。
未完成表示采样边界内开始但尚未记录结束；不会把这些尾部样本记成零耗时。
各行计数是该阶段操作数，源 Surface 数、批次数和矩形数不同，不能逐行等同于屏幕帧数。
未执行的阶段保持零值；例如尚未启用私有 scanout 翻页的后端没有 `intel-flip` 样本。
`present-fence` 的失败计数还可能包含队列准入时的 BUSY 重试，需结合驱动日志判断原因。
字节数是逻辑处理量；`source-copy` 仅计实际复制行，缓存同步计传入范围，不等于内存总线流量。
`fbdev-copy` 当前只覆盖桌面发布调用，不覆盖应用直接写 `/dev/fb0` 的路径。

## 实现和边界

`graphics/perf.cpp` 保存固定大小统计，无动态分配，无采样日志。默认关闭时不读取时钟。
更新统计使用独立短锁，时钟、用户地址复制、VFS、日志和绘图均在锁外进行。
一个会话令牌配对开始/结束；采样停止、重新开始后，旧的异步完成不能混入新会话。
用户程序关闭或被终止后，worker 在 120 秒上限自动关闭采样。
采集本身仍会带来时钟和短锁开销，最终性能结论需辅以关闭诊断后的相同操作观察。

`/dev/gfxperf` 为仅暴露聚合计数的流设备，不暴露像素、地址或设备寄存器。
写入严格匹配的 `start\n`/`stop\n` 控制采样，已有会话时拒绝重复开始。
一次 read 至少提供 `sizeof(GraphicsPerfSnapshot)`，返回一份一致的固定布局快照，忽略流偏移。
ABI 见 `include/graphics/perf_abi.h`。控制接口只改变诊断，不重置设备，不提交绘图。
此为全局诊断会话；同一系统应只运行一个测试程序。
最终报告在停止采样后逐行限速输出，避免填满串口的有界记录队列。

`--smoke` 缩短用例并自动退出，`--open`/`--move`/`--drag` 选择启动用例。
默认用例和开窗用例每次绘制后保留约 800 ms，再检查当前采样中未完成的合成/Fence；
收尾再等待约一秒并最多额外检查三秒。此等待只为隔离样本，不算应用刷新完成承诺。
任何错误、提前关闭、尾部未排空或自动采样超时都标记 `INCOMPLETE`。
自动测试不修改正常应用的启动频率、渲染回退、同步或 checkpoint 规则。

## 验证

```bash
python3 -m unittest tests.test_graphics_perf tests.test_gpu tests.test_managed_async tests.test_sheet_damage -v
python3 tools/gen_ninja.py --out build.ninja
./ninja -f build.ninja all -j4
IMAGE_TOOLCHAIN=gcc ./ninja -f build.ninja installer.iso -j4
```

构建前遵守 `docs/BUILD_LOCK.md`。宿主测试检查关闭时不读时钟、会话隔离、桶边界、
跨线程一致性、设备短读/非法命令和自动关闭。QEMU 另验证真实应用、登录、全屏/窗口操作、
结果输出及 CPU 回退；这些都不能替代 6300U 上的性能数据。

自动桌面测试使用已创建 `g2duser` / `framepass123` 账号的测试 FAT 镜像，始终操作其临时副本：

```bash
python3 tests/run_graphics_perf_qemu.py --image /path/to/fixture.img --artifact-dir /tmp/gfxperf-cpu --backend cpu
python3 tests/run_graphics_perf_qemu.py --image /path/to/fixture.img --artifact-dir /tmp/gfxperf-basic --backend auto --device basic
python3 tests/run_graphics_desktop_vmware.py --image /path/to/fixture.img --artifact-dir /mnt/c/path/to/vmware-desktop --mode both
```

QEMU 性能脚本运行 F/O/M/D 四个用例，验证完整统计报告及真实拖动；普通桌面回归还可用
`tests/run_graphics_desktop_gpu_qemu.py --device basic --mode both --full` 验证窗口像素、截图、
15 个文件管理器窗口和控制中心。各脚本的 `--binaries` 可指定冻结的同版内核、EFI 和图形模块；
性能脚本另需同版 `gfxperf.elf`。VMware 使用 Windows Workstation、`vmrun.exe`、`python.exe`、
PowerShell、`qemu-img`、mtools 和 Python `cryptography`，通过本次创建的虚拟机控制台观察画面。
其 `mks.enable3d=TRUE` 仅是请求，实际加速须核对 guest 原生初始化、设备命令和宿主 `vmware.log`。

## 6300U 实机记录（2026-11-20）

用户在内屏 1920×1080、PCI `8086:1916` 上完成四个用例，确认未修改默认后端配置。
照片中的四组结果均为 `caps=0`、GPU/CPU 命令 `0/0`；managed 提交、Fence 和 Intel 阶段全部为零。
这说明采样期间没有启用原生 GPU 渲染，尚不能判断是配置内容、初始化、自测、显示接管还是运行中回退。
CPU 命令计数只统计 managed 队列内的 CPU 命令，legacy CPU 合成不会增加该计数。

| 用例 | compose-wall 平均 / 最大 ms | cpu-publish 平均 ms | fbdev-copy 平均 / 最大 ms |
| --- | --- | --- | --- |
| full | 103.95 / 263.07 | 13.85 | 71.65 / 165.91 |
| open | 15.85 / 84.36 | 1.98 | 10.05 / 31.35 |
| move | 36.53 / 89.81 | 4.43 | 26.15 / 78.72 |
| drag | 42.01 / 97.99 | 5.84 | 31.86 / 75.34 |

这些是不同操作集合的聚合经过时间，不能相加或用最大值拼出一帧延迟。
`open` 的 app-call 和 `drag` 的 fbdev-copy 各有一个采样边界未完成项，照片没有显示阶段失败。
原照片及逐行人工转录保存在本地 `out/graphics-perf-20261120/intel-6300u/`，未取得 guest 文本日志。
新版会把启动串口记录保存在 `/var/log/xj380/serial-current.log`；系统盘不可写时尝试
`/tmp/xj380-serial.log`。登录后直接取该文件，无需抢拍右下角调试框，详见
[串口日志文件](SERIAL_LOGGING.md)。已交付的旧 ISO 不含此功能，不能从中补取已经覆盖的记录。
下一步需核对启动时的 `gpu skylake:` 自测与 `gpu desktop:` 初始化/回退日志，先定位原生后端
未启用的具体环节，再安排 Intel 路径性能优化；本组结果不作为 GPU 加速性能验收。

## 图形调用计数修正（2026-11-20）

图形分发器正常处理的调用现在显式完成 `app-call` 样本；交给其他系统调用提供者处理的
请求会取消探测，不增加样本、失败或未完成数量。空寄存器请求不开始采样，窗口绘图被
拒绝等真实提前退出仍保留失败计数。旧版本把正常结束和未处理请求都记为失败，不能用
旧版 `app-call` 失败数判断 GPU 是否故障。采样结束时仍在执行的调用继续计入未完成数量。

`test_graphics_perf.py` 直接执行生产分发器与计数器，检查非图形请求、正常矩形调用和
无效窗口；另验证取消探测的并发计数、会话隔离及关闭采样时不读时钟。

## 6300U 启动文件日志（2026-11-21）

`out/6300u-log/serial-current.log` 与 `serial-previous.log` 的两次启动均记录：

```text
gpu desktop: backend policy=auto source=missing-config
gpu desktop: primary vendor=8086 device=1916
gpu skylake: device start status=-3
gpu desktop: init step=skylake-initialize status=-3
```

`-3` 为 `G2D_NO_MEMORY`。设备启动已经失败，BCS 像素自测没有执行；此前紧随其后的
`Gen9 BCS self-test status=-3` 沿用了启动返回值，不能把它解释成 GPU 执行后的像素失败。
两轮均继续使用 CPU，`caps=0`，managed 和 Intel 各阶段无样本；默认配置及 PCI 识别已排除。

| 文件 | full compose-wall 平均 / 最大 ms | fbdev-copy 平均 / 最大 ms | app-call 失败 / 未完成 |
| --- | --- | --- | --- |
| current | 122.12 / 278.01 | 68.56 / 133.25 | 0 / 0 |
| previous | 129.22 / 276.53 | 72.12 / 129.48 | 0 / 0 |

现有文件未细分设备启动内部的映射和分配步骤，因此尚不能据此唯一确定分配失败的位置。
新增回归复现了固件占满 HHDM PDPT 时，旧 MMIO 地址映射被拒绝并返回同一错误；新的保留区
移到已建立的内核堆共享 PML4 项中，避开固件直接映射，同时保留禁止覆盖页表及大页的检查。
新日志分别记录寄存器映射、GGTT 映射、arena、ring/status 内存及 BCS ring 启动状态，
并区分页表冲突和 DMA32 分配失败。此修复需再次实机核对，不能将宿主页表模型通过记为
6300U GPU 加速已通过。

## 6300U 后续日志与显示能力分离（2026-11-21）

最新两轮已通过 MMIO/GGTT 映射和 BCS 像素自测，但显示配置返回 `G2D_UNSUPPORTED`，
桌面仍报告 `caps=0`。full 的 compose-wall 最大值分别为 88.33 和 87.58 ms；用户观察到
明显改善但仍有卡顿。采样按损伤操作统计，不能将平均值直接换算成帧率或 GPU 加速倍数。

后续实现将健康的 Intel 渲染与显示接管分别注册：显示布局未支持时仍允许 GPU 渲染，
保留固件输出并按损伤复制。`display-mirror` 记录该复制的耗时，实际启用与改善幅度须由
新实机日志核对。详细能力选择、错误处理、诊断字段和验收步骤见
[Intel 渲染与显示输出](GRAPHICS_INTEL_RENDER_OUTPUT.md)。

后续两份 6300U 日志均在 RCS 首个混色像素读回被拒绝，BCS 自测成功，但桌面仍为
`caps=0`。单次 compose-wall 最大约 277–279 ms，不能视为 GPU 执行耗时。新的处理只在
已完成的像素拒绝后，`f67e9b66` 曾停止整个设备并重建 BCS；用户反馈该版本在安装环境
出现约 1 秒的刷新，具体初始化失败步骤尚无该次日志佐证。后续修正将停止范围收窄至
RCS，持续保留原 BCS/GT/GGTT 与固件输出，在原 BCS 上复测后继续注册矩形和复制能力。
安装器恢复并保持 `f67e9b66`，不以修改界面代替驱动恢复。纯 CPU 回退仍保留 RAM 合成
和局部输出；未知 DMA 继续隔离。RCS 硬件正确性和新版本实机流畅度均仍待验证。

## 6300U USB v2 实机日志（2026-11-22）

本轮 `serial-current.log` SHA256 为 `f70c589b63b3d9a9f12a8938af9b12e879acd02ac179dec9952f0adf67c77a97`。
启动同步重扫已找到绑定 U 盘，FAT 根及内核校验成功。Intel `8086:1916` 的 BCS 自测和
RCS 拒绝后的原 BCS 复测均成功，注册 `caps=3`；full 记录设备/CPU 命令 `44/238`。
因此，本轮已执行 GPU fill/blit，但混色仍由 CPU 完成，不能将所有合成记为 GPU 加速。

| 阶段 | 次数 | 平均 / 最大 ms |
| --- | --- | --- |
| compose-wall | 17 | 318.34 / 890.44 |
| render-fence | 55 | 68.28 / 407.18 |
| display-mirror | 20 | 92.75 / 267.99 |
| intel-upload | 48 | 8.41 / 14.25 |
| intel-download | 28 | 9.73 / 11.65 |
| intel-cache-sync | 76 | 7.32 / 11.75 |

父子阶段互相包含，不能相加为一帧耗时。全部已完成样本均为零失败、零未完成。
本轮显示翻页没有执行，`display-configure` 在 `PLANE_SURFLIVE=0x20`、期望地址零时拒绝。
RCS 的 8×2 fill 探测应改变 64 字节，实际仅改变 32 字节，首个错误在 byte 4。

后续修复将 packed V 像素编号先写为连续 16-bit word，再扩展为 32-bit DWord；原先直接
使用 DWord 步长违反 EU packed integer immediate 的目标区域约束。宿主解释器现按指令
类型处理寄存器字节宽度，并拒绝旧指令的非法步长。显示路径只比较 `PLANE_SURFLIVE[31:12]`
地址字段，在准入、验证、翻页和恢复中一致忽略保留位；真实地址变化及其余显示条件仍拒绝。
约束依据及验收范围见 [Intel 渲染与显示输出](GRAPHICS_INTEL_RENDER_OUTPUT.md)。

宿主模型与反向对照不证明已降低 6300U 实机延迟。更新后仍需核对 RCS 全像素自测、显示
配置结果、实际 GPU/CPU 命令与相同 full/open/move 用例；不能通过关闭自测公布混色能力。

## USB v3：GPU 混色与显示成功后的延迟（2026-11-22）

最新日志归档为 `out/6300u-transfer-20261122/hardware-log/serial-current.log`，SHA256 为
`43124025d51a26063633e36b8db145789c7a68622f6136ac2a6d20005e7c34e5`。
RCS 探测改变 64/64 字节，全像素自测、display-configure、driver/display-register 均返回 0，
输出为 1920×1080 原生显示。三个用例全部 `caps=7`，GPU/CPU 命令分别为
full `189/0`、drag `3102/0`、move `1184/0`。

| 阶段平均 ms | full | drag | move |
| --- | --- | --- | --- |
| compose-wall | 325.99 | 201.92 | 127.99 |
| render-fence | 144.91 | 106.30 | 73.84 |
| intel-upload | 8.96 | 6.40 | 4.46 |
| intel-download | 10.02 | 9.26 | 8.86 |
| intel-cache-sync | 6.17 | 5.10 | 3.76 |
| intel-scanout-copy | 18.41 | 17.04 | 14.17 |
| intel-flip | 12.23 | 14.44 | 13.41 |

这些阶段互相包含且部分次数不同，不可相加、换算为显示帧率或视为 GPU 时间戳。
display-mirror 三组分别复制 `16/64/26 × 8100 KiB`，scanout-copy 分别
`16/60/26 × 8100 KiB`，均是整屏面积。小区域下载也同步完整的显存分配。
drag 的 present-fence 有 4 个失败样本，已接受的 Intel present 全部成功且没有设备恢复。

USB v4 将现有损伤信息接入 Intel 镜像、区域上传及双缓冲显示，并按相交行维护 CPU
缓存，支持的 CPU 使用 CLFLUSHOPT 批量同步。队列拒绝且未调用显示后端的 BUSY 会
取消采样并重试；真实错误仍计失败，完成前的样本仍计未完成。
设计和验证范围见 [Intel 渲染与显示输出](GRAPHICS_INTEL_RENDER_OUTPUT.md)。
当前实机结果只证明 v3 已启用完整 GPU 路径，v4 的速度仍待同机测试。

## USB v4：全屏改善、局部拖动仍慢（2026-11-22）

日志 SHA256 `ed64198c80794bb44437e813cba30cbe43c0173919a1ee0231c24d946da35756`，
归档于 `out/6300u-local-refresh-20261122/hardware-log/`。用户反馈全屏刷新已几乎没有可见
卡顿，鼠标和拖动仍明显卡顿。RCS 自测及原生显示继续成功，缓存路径为 CLFLUSHOPT。
full/drag 的缓存同步平均耗时分别为 0.55/0.47 ms；drag 合成平均 208.33 ms、渲染完成
平均 78.54 ms，源图比较/复制平均 1.92 ms，共 2971 次。相关阶段有嵌套，不能相加。

进一步检查发现 Peek 每帧使用整屏源图，即使当前损伤仅几个像素。v5 从整屏图中借用
当前损伤的矩形视图，保留原屏幕 stride，并将每个 Peek run 的源坐标转换为局部坐标。
同一帧所有 run 共用该视图，分批/恢复期间仍同步复制到 managed storage，不保留借用。

源图池现在优先匹配前一轮同地址、同容量的空闲槽，每一帧仍逐行比较像素；地址相同
不等于内容未变。内容和逻辑尺寸都未变时复用已算出的不透明性，变化时重算。只把发生
变化的行区间标为 CPU 写入损伤，以便现有区域上传继续保留 GPU 常驻内容。

Intel 与现有 VMware 策略一致，对不超过 16384 像素的区域使用 CPU 快速合成；大面积仍
走 GPU，显示仍使用原生 GPU 路径。直接 CPU 合成的 fill/layer/Peek 命令现在也记入
GFXPERF 的 CPU 命令数，因此不能再用旧版 `cpu=0` 作为小区域路径的比较基准。

新增测试在 1920×1080 背景上连续刷新偏移不同的 32×24 区域，核对区域外像素、Peek
alpha 端点、原始 stride 及临时源图容量；另检查同尺寸图层重排时的缓存复用和同地址
像素/alpha 变化。软件检查和 USB 启动检查不能替代 6300U 的鼠标与窗口拖动验收。

## USB v5：局部优化已执行，但仍不足以流畅（2026-11-22）

原始日志 SHA256 `2b2de60fd5f1034b0fa0f410df3c3d41806cc95327269df010f1ba6ffc6adaf2`，
保存在 `out/6300u-occlusion-20261122/hardware-log/`。full 为 `caps=7 device=161 cpu=20`，
drag 为 `caps=7 device=3389 cpu=141`，自测和原生显示均成功。拖动合成平均 158.14 ms，
源图处理平均 0.95 ms，渲染完成平均 78.55 ms，显示拷贝/翻页平均 12.86/13.71 ms。
用户仍观察到明显局部卡顿；这些嵌套阶段不可相加或直接换算显示帧率。

v6 在私有快照上建立 32×32 tile 的保守遮挡计划。只有被后续图层完全覆盖且每个像素
alpha 都为 255 的 tile 才省略下层绘制。可见区域按连续行合并，源图也按可见片段借用，
避免为窄边框上传被遮住的窗口中部。半透明边缘、透明孔洞及 Peek 的原像素规则保留。
计划只在大面积 GPU 合成中启用；内存不足时仍完整绘制，不改变快照代数与生命周期门。

片段游标只在命令接受后推进。PENDING 会重试同一片段，防止重复混色或漏画。生产桌面
模型将三层 320×240 全覆盖场景的图层绘制量从 230400 像素降为 76800；保留半透明
边缘及透明孔洞时为 150528。两个场景均对比全部像素，并延迟设备完成检查暂停恢复。
独立随机场景另检查非重叠片段、负图层偏移、非整 tile 损伤和可选存储不足的完整回退。

Skylake 同步等待先提供最多 32 次、200 µs 预算的短轮询，再沿用原休眠与设备超时。
这是对“小任务已完成但调用方尚未观察到”的等待优化；不是放松设备完成条件。模型验证
提前完成无需休眠，预算耗尽后仍休眠；所有原有超时、故障隔离和固件显示恢复检查继续运行。
其对 6300U 的实际收益仍待新日志确认。


## USB v6 实机结果与 v7 批内状态复用（2026-11-22）

本轮日志 SHA256 `f74d7684781ff518af77f82902ad18b1c485eb44147a88790c9e68f6137c3335`，
原件保存在 `out/6300u-batch-state-20261122/hardware-log/`。用户已确认鼠标单独移动流畅、
全屏刷新正常，但窗口拖动仍非常卡顿；权限申请界面的鼠标卡顿也一直存在。Intel 自测
及原生显示成功，drag 为 `caps=7 device=4439 cpu=72`，合成平均 196.48 ms，渲染完成
平均 91.28 ms。阶段包含异步等待，不能相加、换算帧率或与不同手动动作直接比较。

权限界面原先每个鼠标报告都调用整屏刷新；现在只将鼠标旧、新位置加入损伤队列。
提示出现、切换及关闭仍刷新整屏，点击武装、按下/释放配对和模态输入隔离保持原规则。

Gen9 计算批次原先每条矩形指令都切换 3D/GPGPU 管线并重设 SBA/VFE。现在每组最多
16 条 dispatch 共用这些状态；每条仍有独立不可变页、CURBE、描述符和原生像素程序，
并保留写排空、读失效及 WALKER 后的无选项 MEDIA_STATE_FLUSH。分组限制源自 16-bit
binding table 偏移；跨组及新提交重新建立全部状态。16 条绘制的编码量由 1600 降为
790 DWords，这证明命令开销减少，不能证明实机延迟已消除。

启动的 RCS 填充探针扩为 17 个不同绘制，逐字节检查复用页及跨组后的结果；既有全部
alpha 组合、混色、裁剪和重叠源快照自测继续执行。此更新仅替换图形模块，回退为 v6。
6300U 的拖动及权限界面鼠标效果仍需新一轮实机确认。


## USB v8：全屏刷新完成计时与缓存资格（2026-11-22）

本轮回传原件 SHA256 `d38d713490b32789709e074284b7d961747d959f80647a144bf6a1c6ccade184`，
保存在 `out/6300u-timeline-20261122/hardware-log/`。原生自测和显示成功，drag 的合成
平均 142.79 ms、渲染完成等待平均 85.93 ms、呈现完成等待平均 164.50 ms。动作和刷新
范围不同，不能直接与上一轮计算提速百分比；这些嵌套阶段也不能相加或当作 GPU 指令耗时。

现在记录刷新请求到呈现完成被观察到的整条时间线。每个请求在队列锁外读取时钟；锁内
仅更新最早、最晚和全屏请求时刻，允许多 CPU 的锁到达顺序与时钟顺序不同。出队后在
独占合成门内关联本轮元数据，合成/发布完毕才交给显示服务。已提交的旧帧与尚未提交
的新帧分别持有计时记录，后者不能消费前者的完成通知；呈现拒绝时保留请求等待重试。

`serial-current.log` / `serial-previous.log` 中的 `FRAME_TIME` 含以下字段：

| 字段 | 含义 |
| --- | --- |
| `kind=full` | 此轮含整屏损伤，或合并范围已提升为整屏；`large` 为其他大面积刷新 |
| `requests` / `full_requests` / `coalesced` | 原始损伤请求数、显式整屏请求数、呈现前被更新帧合并的轮数 |
| `queue_us` / `queue_latest_us` | 最早/最晚请求到最终这一轮开始捕获的时间 |
| `compose_publish_us` | 捕获、合成、异步等待和 CPU 发布完成的总墙钟时间 |
| `ready_to_submit_us` | 发布完成到显示提交的时间，包含等待上一次呈现、镜像复制与提交节流 |
| `present_observed_us` | 显示提交到本服务观察到呈现完成，包含排队、传输和调度 |
| `total_us` | 最早合并请求到呈现完成被观察到；不是各 GFXPERF 阶段之和 |
| `full_total_us` | 最早显式整屏请求到完成；没有显式整屏请求时，使用这轮提升为整屏的最早请求 |
| `done_ns` / `status` / `endpoint` | 完成观察的单调时刻、结果和终点类型 |

`endpoint=gpu-fence-observed` 表示原生呈现 fence 完成已被观察；`cpu-copy-complete`
表示固件/CPU 显示复制完成。它不测量用户态绘图、窗口创建之前的工作或实际扫描到像素
发光的时刻。被合并的请求共享一次最终呈现，不会伪造为多个独立显示帧。单位为微秒，
`1000 us = 1 ms`。失败记录与正常记录分开，不能用失败记录计算完成延迟。

完整屏幕每轮记录，其他大面积帧每四轮抽样一次。小块鼠标刷新不输出逐帧诊断。完成记录
先保存在固定 256 项环中；原生 RCS 批次在 GFXPERF 开启时每八批抽样一次，使用独立的
128 项单生产者/单消费者环。采样停止且大面积合成/呈现已静止 500 ms 后，才按至少
100 ms 的间隔分批输出，避免日志本身不断重画右下角调试框。溢出会输出
`FRAME_TIME_DROPPED` / `INTEL_BATCH_DROPPED`，不隐瞒样本丢失。

`INTEL_BATCH` 给出 CPU 编码/提交时间、首次轮询延迟，以及提交到完成观察的时间和轮询
次数。它是采样的驱动墙钟上界，不能当作 GPU 硬件计数器时间，也不能未经关联直接与
全屏记录相加。`accepted_ns` / `done_ns` 可用于核对事件先后。

像素数据现在单独使用 MOCS 表项 2，在启动完整像素自测通过后采用 L3/LLC WB；状态和
指令仍使用 UC 表项 1。缓存模式出现已完成的像素不一致时，用新的私有票据代数验证 UC
路径。通过则继续 RCS 混色；失败/超时仍按原准入和隔离规则处理。旧的失败探针保持
设备所有权，直到安全停止，避免在缓存切换前复用其页。内核、EFI 和根分区绑定不变；
本版的实机速度及计时结果仍须 6300U 验证。

## USB v8 实机回归与 v9 修正（2026-11-22）

回传日志 SHA256 `8f8f401999c260faccbba644941bd22d31c589449edcba3dce34c1117c05337d`，
原件保存在 `out/6300u-cursor-20261122/hardware-log/`。用户确认 v8 的鼠标比 v7 更慢，
窗口拖动仍卡顿。WB 像素自测和原生显示均成功，drag 为 `caps=7 device=3317 cpu=78`，
合成平均 137.06 ms、渲染完成等待 78.29 ms、呈现完成等待 106.30 ms。手动操作范围和
样本数不同，不能据此宣称比 v7 提速。`FRAME_TIME` 的拖动相关大面积样本约 281–585 ms；
full 的 id 11–21 为 258–581 ms。登录期间的长排队样本单独保留，不当成稳态刷新速度。

九个原生批次样本的首次轮询延迟为 0.234–3.418 ms，而提交到完成观察为 19.700–104.651 ms。
这反对“驱动提交后一直没有获得首次轮询”的解释，但仍包含后续轮询间隔和调度，不能
视为 GPU 硬件计时。现有流水线还有 GPU 结果回读、CPU 发布、显示上传和翻页。

v8 的逐帧串口输出会改变调试框代数，显示路径随后强制上传整屏。v9 把 `FRAME_TIME`、
`INTEL_BATCH` 和丢失标记交给模块内的独立文件任务，图形线程仅格式化并加入固定队列，
不进行串口、屏幕或文件操作。队列容量为 256 个 1024 字节槽位，压力丢弃整条记录并
注明数量；短写和临时错误保留当前块及偏移重试。文件每轮上限 4 MiB，保留当前和上一轮。

新计时文件是 `/var/log/xj380/graphics-current.log` 与 `graphics-previous.log`；原来的
`serial-current.log` 和 `serial-previous.log` 继续保存启动和普通串口内容。系统目录不可写
时尝试 `/tmp/xj380-graphics.log`。文件任务仅使用原 USB 内核已经导出的接口，不更新内核。
测试后请复制整个 `/var/log/xj380` 目录，避免漏掉计时文件。

同时恢复 v7 的 UC 数据策略和已有准入/隔离规则。原生纯复制与 RGB 清零 alpha 的程序
不再读取未使用的旧目标像素，也不提取未使用的 alpha；其每组数据消息由三条降为两条。
格式转换、裁剪、别名快照和混色保持原语义。此命令/访存减少可验证，实机拖动效果仍待确认。


## 6300U v10 独立光标（2026-11-22，待实机验证）

v9 实机日志确认 Gen9 BCS/RCS 自测、原生 1920×1080 显示都已启用；用户仍报告静止桌面上
单独移动鼠标也卡顿。drag 会话中 render-fence 平均 77.82 ms、present-fence 平均 54.82 ms。
这些计时有嵌套，不能相加作为帧耗时，也不代表 GPU 时间戳。

v10 在原生 Skylake pipe A 显示配置可证明安全时使用 64×64 ARGB 光标平面。位置更新只写
CUR_POS/CUR_BASE，不提交 RCS/BCS 批次、不刷新主画面。软件光标从场景快照中排除，其位置
变化不再使窗口快照代次失效；权限提示仍使用同一指针、原有点击配对和授权规则。
先发布一张不含软件光标的全屏画面，等相应主画面呈现完成后才显示硬件光标。

光标使用独立 DDB 区域，保留主画面的分配和水位。只允许已验证的线性 32-bpp、无缩放、
单 pipe 模式：64 像素宽光标沿用主画面 level-0 水位作为保守上界，其较小行宽不会提高
公式的选定结果；分配至少 32 块且严格大于该水位。禁用光标高层及 transition 水位，
不启用新的低功耗状态。DDB 无空余、固件已有光标、非二值 alpha 或形状缓存耗尽时，
恢复软件指针，主画面加速策略不变。

八个光标槽位均为 64 KiB 对齐，映射尾部满足额外两页要求；位图一旦提交即不覆盖。
停用先撤回更新租约，再确认原地址和两次新 vblank；超时保留 GGTT/DMA，不能当作退休完成。

串口中的 `gpu skylake cursor: prepare status=0` 证明资源配置已通过；
`independent plane visible; motion bypasses scene queue` 证明光标路径已切换。
QEMU 普通 VGA 仅验证软件回退、桌面及权限界面；寄存器模型不替代 6300U 的显示/拖动验收。
更新包只替换 `/system/mod/graphics.sys`，保留 v7 回退模块，不更改安装界面或旧 USB 内核。
