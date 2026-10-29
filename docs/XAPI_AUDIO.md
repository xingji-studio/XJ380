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
GetDeviceInfo 查询。应用欠载只为该流补静音并按发生欠载的混音周期累计 underrun_count，不停止其他流。
硬件环未能及时补入时，后端停止 DMA 并把流置为 ERROR，不把可能重播的内容算作新播放。
V1 暂不自动恢复这种设备级失败，需要重启音频后端（当前随系统重启）。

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

播放器当前每进程最多 16 个实例；继承到 fork 子进程的播放器句柄返回 -EBADF。为避免
使用多线程 fork 时复制的锁/分配器状态，子进程在 exec 前新建播放器返回 -EOPNOTSUPP。进程退出由内核
回收流、线程和文件表；正常 Close 会先等待工作线程完全退出，再释放解码器和栈。播放器不是
硬实时回调接口，也不会从内核调用应用函数。

## 构建和验证

```sh
python3 tools/gen_ninja.py --out build.ninja
ninja -f build.ninja all
python3 -m unittest discover -s tests -p 'test_audio*.py' -v
```

`out/audio-demo.elf` 被安装到 `/apps/audio-demo.elf`。它通过串口报告并发 PCM、
重采样、硬件帧计数和排空结果，并播放参数指定文件；未传参数时执行 PCM 检查，并在文件存在时读取测试镜像中的
`/xaudio-test.wav` 和 `/xaudio-test.mp3`（测试资源不随正式镜像安装）。
播放器使用现有 dr_mp3：构建时仅适配平台 include，生成 `out/xapi/audio_mp3.h`，不修改解码器源码。

## 2026-10-29 验证记录

- Ninja `all` 全量构建通过；构建图 28 项测试通过。
- 音频自动测试覆盖 C ABI、调用号冲突、混音/饱和、音量/静音、权限、部分写入、超时、
  句柄隔离和旧句柄撤销；用户态播放器覆盖八种整数 WAV 组合、跳转、暂停、停止、关闭线程及 fork 隔离。
  主机测试启用 ASan/UBSan；此环境禁用 LeakSanitizer。
- 四核 QEMU 临时镜像中，并发 PCM、44.1/48 kHz 重采样、硬件帧计数和排空，以及 WAV/MP3
  异步播放、完成、跳转和线程回收全部通过。捕获波形含两路测试频率，峰值 7000，符合输入混音幅度。
- 独立临时测试账户完成正常 GUI 登录、桌面和 Dock 启动，打开控制中心并连续启动三个文件管理器实例；
  期间音频后端未报告超时或补入失败。以上不是物理声卡或低延迟性能认证。
