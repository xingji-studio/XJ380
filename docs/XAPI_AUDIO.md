# XAudio V1

XAudio 是 XAPI 的 PCM 音频流接口，头文件为 `xaudio.h`；用户态文件播放器使用
`xaudio_player.h`。两者已由 `xapi.h` 引入。系统调用入口为 `XAPI_AUDIO`（7495）。

## 实现范围

- 一个 HDA 共享输出端点（ID 1，ID 0 表示打开时选择默认设备）。
- 独立的进程所属音频流、并发混音、每流音量/静音和授权的设备主音量/静音。
- 交错 S16_LE，单声道或双声道（L/R），8000、11025、16000、22050、24000、32000、44100、48000 Hz。
- 内核使用整数线性插值重采样到 48000 Hz、双声道；宽整数混音后饱和转换。
- 用户态异步播放器支持整数 PCM WAV（8/16/24/32 位）及 MP3，按块读取和解码。

首版不提供录音端点；打开输入流或调用 Read 返回 `-EOPNOTSUPP`。设备热插拔、
自动切换、共享内存传输、poll 描述符和持久配置加载留待后续实现。主音量是运行时
设置，不会自动读写 `/config`；后续持久化应使用 `/config/audio/`，个人偏好放在用户目录。

## PCM 流契约

所有描述符/输出结构先填写 `size = sizeof(...)` 和 `version = XAUDIO_ABI_VERSION`。
V1 严格检查结构大小；输入描述符的保留字段为零。公共结构不包含内核指针。

Enum 返回设备数量；Read/Write 返回传输帧数；其他操作成功返回 0，失败返回负 errno。
音频接口直接返回错误，不使用 POSIX 包装层的 `-1/errno` 转换。

一帧包含同一时刻所有声道的采样。双声道 S16 一帧是 4 字节。Write 允许部分写入，
单次最多接收 256 帧，应用必须按返回值推进地址。返回后可以复用已接收部分的缓冲区。
同一流的并发写入以发布顺序排列；需要确定数据顺序的应用应使用单个生产者。

`timeout_ms` 为 0 时立即操作，-1 时无限等待（可被信号中断），正数为等待上限。
没有空间时立即写返回 `-EAGAIN`，超时返回 `-ETIMEDOUT`。控制命令中止等待返回 `-EINTR`。
关闭后的新操作返回 `-EBADF`。Wait 也可能因错误事件立即成功返回，调用者必须检查 events。
当前等待以 1 ms 的调度睡眠检查条件，不忙轮询；调度延迟仍可能增大实际唤醒时间。

Open 创建 READY 流，允许预填。缓冲容量默认 4096 帧，可指定 256–8192 帧；唤醒阈值
默认 1 帧。内核当前预留 64 条流的固定存储，耗尽返回 `-ENOSPC`；此配额限制音频资源，
不限制应用实例或应用启动频率。Write 不隐式开始播放。

| 命令 | 行为 |
| --- | --- |
| START | READY/RUNNING → RUNNING；PAUSED 使用 RESUME。 |
| PAUSE | RUNNING → PAUSED，保留队列；重复暂停成功。 |
| RESUME | READY/PAUSED/RUNNING → RUNNING。 |
| STOP | 丢弃软件队列，重置重采样相位，回到 READY，并中断已在等待的写入/Wait。 |
| DRAIN | READY/RUNNING/PAUSED → DRAINING，继续播放剩余数据，期间写入返回 `-EBUSY`。 |
| Close | 撤销句柄并丢弃队列；已混入设备缓冲的数据仍可能播放。 |

DRAIN 完成后回到 READY，DRAINED 保持有效，直到 START、RESUME、STOP 或新增写入。
空流排空立即完成。暂停/停止/静音影响之后生成的混音块；公共 DMA 中已有的声音存在尾音。
DRAIN 根据 DMA 完成确认结束，覆盖最后不足一块的数据；不以估算时长睡眠代替播放进度。

`submitted_frames` 是接收量；`played_frames` 是硬件确认量，按本流采样率计数；
`dropped_frames` 是 STOP 丢弃量；`pending_frames` 包含软件队列及已进入混音/设备流水线的量。
这些计数从 Open 起累计，STOP 不清零。`submitted = played + dropped + pending`。
Query 返回状态快照、单调时间戳、延迟估计和进度精度说明。延迟估计包含软件队列及
整个硬件环的保守预算，不是声学测量值。`position_flags` 表明是块级硬件确认进度。

初始 HDA 后端使用八个 1024 帧周期（约 170.7 ms），优先承受调度抖动；具体值通过
GetDeviceInfo 查询。没有待播放的数据和仍在硬件中的有效帧时，后端停止 DMA；Open、预填、
暂停后的空闲及等待文件授权不会独自启动硬件。START/RESUME/DRAIN 有待播放数据时才启动一个新环。
应用欠载只影响该流，不停止其他流；实际生成静音的混音周期计入 underrun_count。
硬件环未能及时补入时，后端停止 DMA 并把当时的流置为 ERROR，不把可能重播的内容算作新播放。
错误句柄继续报错；应用关闭后重新 Open 可以启动新会话，无须因一次 DMA 失步重启整个系统。
重新初始化复用并清零 DMA 缓冲，重置进度和完成凭据，避免重播旧样本或重复累计旧帧。

进度以持续采样的 LPIB 字节位置为准，BCIS 完成通知允许重复或与位置读取交错。两次采样之间
间隔达到整圈时才存在无法辨别绕回的风险；两次整块完成之间的间隔不能代替采样间隔。
宿主音频暂停取数时，频繁采样仍可证明位置没有绕回，不增加播放计数；持续五秒没有任何字节
进展才作为独立的设备停滞错误。FIFO/描述符错误和未准备的周期仍立即使本次播放失败。

句柄绑定进程和执行映像。fork 子进程不能操作父进程句柄；成功 exec 和进程退出撤销资源。
关闭/重用槽位期间，进行中的用户拷贝必须重新检查句柄代际与 STOP 序号才能发布数据。
固定槽位存储保证并发关闭时没有待释放的 PCM 指针。中断只推进硬件进度，不操作动态队列；
混音、用户拷贝、分配和等待均在自旋锁外完成，锁内只进行有界的元数据和小块 PCM 操作。

## 音量和设备设置

`XAUDIO_VOLUME_ONE`（65536）为原音量，范围 0–65536，线性增益。SetMute 单独保存静音状态，
不改变音量数值。普通应用只能设置自己的流。GetDeviceSettings 可读主音量；
SetDeviceSettings 仅允许 Root、System、Admin，或具有 ChangeSettings 权限的 Custom 账户。
设备主音量在各流混合后应用，再做饱和转换。

## 使用顺序

```text
AudioOpen → Write 预填 → Control(START)
          → 按返回帧数循环 Write
          → Control(DRAIN) → Wait(DRAINED) 并检查返回事件 → Close
```

在 GUI 主线程使用立即写入，或让工作线程供数。Wait 的 WRITABLE 按唤醒阈值报告；
Write 可以接收低于阈值的剩余空间。流句柄不是文件描述符。

## 文件播放器

```text
AudioPlayerOpen(path, &player)
AudioPlayerPlay(player)
AudioPlayerQuery(player, &status)  // PLAYING → DRAINING → COMPLETED
AudioPlayerClose(player)
```

播放器使用私有用户态 clone 工作线程、独立栈和关闭时 join。Open 解析文件并创建 READY 流，
Play 开始供数，Pause 保存位置，Stop 回到起点。Seek 同步执行：清除旧软件队列、等待旧硬件尾音，
再建立新播放位置基准。MP3 跳转可能需要扫描文件。MP3 时长初始报告 DURATION_UNKNOWN；
WAV 时长可由头部得出。播放完结事件由底层流排空确定。Query.error 给出异步错误。

播放器使用 8192 帧的软件队列，每次唤醒连续处理部分写入，填满可写空间或达到有界批次后再
休眠。内核单次 Write 最多接收 256 帧；只写一次就休眠会把供数速率限制在调度唤醒频率上，
在较粗的时间片下无法持续播放 44.1/48 kHz 音频。批处理不改变每帧的偏移、部分写入和错误处理。

播放器当前每进程最多 16 个实例；继承到 fork 子进程的播放器句柄返回 -EBADF。为避免
使用多线程 fork 时复制的锁/分配器状态，子进程在 exec 前新建播放器返回 -EOPNOTSUPP。进程退出由内核
回收流、线程和文件表；正常 Close 会先等待工作线程完全退出，再释放解码器和栈。播放器不是
硬实时回调接口，也不会从内核调用应用函数。

## 构建和验证

```sh
python3 tools/gen_ninja.py --out build.ninja
./ninja -f build.ninja all
python3 -m unittest discover -s tests -p 'test_audio*.py' -v
python3 -m unittest discover -s tests -p test_hda_audio.py -v
python3 tests/run_audio_qemu.py
python3 tests/run_audio_qemu.py --backend sdl --memory 8192 --no-fault --mp3-seconds 30
python3 tests/run_audio_gui_qemu.py --full-track --relaunch
python3 tests/probe_sdl_audio.py --seconds 300 --samples 2048 --output /tmp/sdl-audio.json
```

`out/audio-demo.elf` 被安装到 `/apps/audio-demo/audio-demo.elf`。它通过串口报告并发 PCM、
重采样、硬件帧计数和排空结果，并播放参数指定文件；未传参数时执行 PCM 检查，再尝试
`/xaudio-test.wav` 和 `/xaudio-test.mp3`。MP3 由镜像脚本从 `resources/星星点灯.mp3` 安装；
未安装的可选样本显示 SKIP，拒绝读取或其他错误判失败，不再将无读取权限当成样本缺失。
播放器通过独立的 XMP3 用户态接口解码 MP3；实现及许可证见 `docs/XAPI_MP3.md`。

## 2026-11-03 DMA 生命周期回归

用户日志记录 `audio: DMA progress stalled/lost (completed=1252 previous=1252)` 后，
旧后台直接退出，之后两次启动 demo 均为 `FAIL open stereo: -5`。该失败发生在打开文件和授权前。
主机专项新增空闲不启动 DMA、暂停/排空、故障句柄隔离、后续新流恢复，以及 HDA 初始化残留中断、
缓冲复用清零和启动失败重试检查。有效播放期间的整个硬件环失步检查继续保留。

`run_audio_qemu.py` 使用副本镜像和临时故障注入内核，先空闲 35 秒，再注入一次真实 HDA
进度调用失败。旧音频后台在之后两次启动都返回 -EIO，录音峰值为 0；修复后的后台让旧流报错，
随后 demo 的并发 PCM、硬件计数、排空、WAV 播放及线程回收全部通过，并播放正式 MP3 的一秒前缀、
停止、跳转并关闭，捕获峰值为 7000。该检查使用四核 QEMU 的 HDA/WAV 后端，未验证整首 MP3
或物理声卡；由宿主退出虚拟机，不宣称完成 guest 正常关机。

后续按默认 SDL 后端复测时，旧的 160 ms 检查在 `advanced=1`、间隔约 166 ms 的情况下仍将
正常位置推进判为失步。现改为每次观察位置、单独检查采样间隔、就绪周期和硬件状态；主机回归
覆盖重复通知、没有 BCIS 的位置推进、连续采样下的宿主停顿、真实漏采整圈和设备完全停滞。
QEMU 的 [HDA 输出实现](https://github.com/qemu/qemu/blob/v8.2.2/hw/audio/hda-codec.c)
也将 DMA 取数限制在宿主音频缓冲的可用空间内，因此不能假定每个完成事件都按固定墙钟间隔到达。

### 默认 SDL 后端的宿主故障定位

重启前，本机的正常登录、Visitor 启动和文件批准均已运行到播放阶段；继续出现的
`HDA loss reason=16` 表示连续五秒没有任何 DMA 字节位置进展。独立于 XJ380 和 QEMU 的
SDL 静音回调也复现了停顿：2048 帧、44.1 kHz 的五分钟对照最初每五秒约 108 次回调，
约 110 秒后开始持续降速，最终只有 2452 次回调，最大间隔约 5.33 秒。
该对照确认了宿主 SDL/PulseAudio/WSLg 消费停顿，单凭来宾内核回归通过不能认定扬声器已恢复。

`tests/probe_sdl_audio.py` 可单独检查宿主回调。增大 SDL 缓冲、调整 PulseAudio 延迟、
更换 PA 后端和关闭 HDA codec timer 的实验在故障宿主上均未解决停顿，未安装为默认配置。
启动脚本默认仍为 `AUDIO_BACKEND=sdl`、`HDA_CODEC=hda-output`，显式环境覆盖继续生效。
`run_audio_gui_qemu.py` 直接使用项目的 `qemu_cmd()`，记录实际参数；`--trace` 可记录 QEMU HDA
和音频定时器事件，`--relaunch` 在整首完成及正常退出后再启动一秒 WAV，检查第二次授权和正常退出。

最终 `ninja all` 和音频、HDA、播放器、解码器、权限客户端及设置读取专项通过。默认 HDA/WAV
故障注入回归为 `AUDIO_RUNTIME COMPLETE failures=0`，捕获峰值 7000。独立桌面测试使用
`SDL_AUDIODRIVER=dummy` 隔离宿主故障，完成整首正式 MP3、硬件排空、跳转和关闭，随后在同一
会话再次从运行对话框启动 demo、批准新的 WAV 文件读取并播放完成；两次均为 `ALL PASS` 和正常
退出码 0。结果位于 `/tmp/xj380-audio-gui-d4ebl16b/result.json`，明确记录 dummy 驱动。
这是四核 TCG 下的来宾流程验证；真实输出另按下面的重启后记录验证。

本机 WSLg 为 1.0.73.2。官方仓库的 [#1342](https://github.com/microsoft/wslg/issues/1342)
报告了相同的逐渐降速症状，[#1508](https://github.com/microsoft/wslg/issues/1508) 报告了相同
WSLg/PulseAudio/Weston 版本下的音频确认链阻塞。这是相关线索，本机尚未取得服务线程栈，
不能据此认定具体内部阻塞点。

### 宿主重启后的真实输出验证

经用户授权执行 `wsl --shutdown`、重新启动 WSL/WSLg 后，默认 512 帧、44.1 kHz 的真实
PulseAudio 回调连续运行 300 秒，共 25853 次，最大间隔 22.893 ms、速率比 1.000509，
`healthy=true`；结果为 `out/sdl-after-restart.json`。

`XJ380-audio-fixed-v3.img` 副本使用默认 `sdl,id=snd0` 和 `hda-output,audiodev=snd0`，
显式选择真实 SDL `pulseaudio` 驱动，完成普通登录、Visitor 文件批准、整首 MP3、硬件排空、
跳转和关闭，随后再次启动 WAV 并重新批准文件读取。两次均为 `ALL PASS`、进程正常退出码 0，
没有来宾 HDA 失步或 DMA 错误；用户确认能听到音乐且播放正常。完整结果为
`/tmp/xj380-audio-gui-u9u69oa7/result.json`，也保存在 `out/audio-fixed-v3-manifest.json`。
QEMU 跟踪仍记录两次 codec 内部 overrun，因此此验证不表示绝对无丢块或低延迟性能认证。

`justrun` 直接使用现有磁盘镜像；重新构建 ELF 不会更新它。需要重建镜像或使用已安装新内核
和应用的副本。`XJ380-audio-fixed-v3.img` 是保留现有镜像数据、仅更新相关产物的副本，
不包含自动化测试账户；原 `XJ380.img` 未覆盖。该副本已完成上述真实音频验证。

## 2026-10-29 验证记录

- Ninja `all` 全量构建通过；构建图 28 项测试通过。
- 音频自动测试覆盖 C ABI、调用号冲突、混音/饱和、音量/静音、权限、部分写入、超时、
  句柄隔离和旧句柄撤销；用户态播放器覆盖八种整数 WAV 组合、跳转、暂停、停止、关闭线程及 fork 隔离。
  主机测试启用 ASan/UBSan；此环境禁用 LeakSanitizer。
- 四核 QEMU 临时镜像中，并发 PCM、44.1/48 kHz 重采样、硬件帧计数和排空，以及 WAV/MP3
  异步播放、完成、跳转和线程回收全部通过。捕获波形含两路测试频率，峰值 7000，符合输入混音幅度。
- 独立临时测试账户完成正常 GUI 登录、桌面和 Dock 启动，打开控制中心并连续启动三个文件管理器实例；
  期间音频后端未报告超时或补入失败。以上不是物理声卡或低延迟性能认证。
