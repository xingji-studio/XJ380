# Linux ABI 文件系统专项

本次比较以外层原始提交 `f643224c`、OpenXJ380 `4a16f090` 和
`origin/code-cube` 的 `4d272725`（2026-08-19）为基准。修改位于
`codex/linux-compat-fs-audit`。最初范围为 Linux 文件 syscall 边界、对应声明/分发和测试；
后续按要求增加 AVX 上下文、waitid/pidfd_open 和独立打包的 KDE 用户空间。
`code-cube` 的内核在外层目录，当前公共内核在 OpenXJ380 子模块；不能按目录直接合并。

## 分支优劣

以下是源码比较，尚未在 `code-cube` 上运行相同 ELF，因此没有两个分支的实测兼容率排名。

| 方面 | code-cube | 当前实现及取舍 |
| --- | --- | --- |
| 接口覆盖 | 已有 timerfd、signalfd、epoll_pwait2、waitid、mknodat 等入口，并有 anonfs 配套 | 本次增加 waitid；其他缺口需要连同对象生命周期和 poll/信号语义处理，不能只复制 switch 分支 |
| FD 并发 | 多处从 FD 队列直接取得裸指针 | `FdOperation` 保持调用期间的对象引用，`FdPositionScope` 串行化共享偏移；保留这一基础 |
| xattr | `getxattr` 返回 ENODATA，`setxattr` 返回 EOPNOTSUPP，未保存属性 | 已有独立 `kernel/syscall/xattr.cpp` 和 ext4/VFS 属性后端；仅数 sys.cpp 的函数会误判 |
| 截断 | 成功后把大于新长度的当前偏移压回文件尾，部分后端错误统一改成 EIO | 当前原本就保留偏移和后端错误；本次补充负长度、只读/O_PATH 和节点类型校验 |
| renameat2 | flags=0 转交 renameat，其他 flags 返回 EOPNOTSUPP | 本次接入同等基础功能，并对未知位及互斥组合返回 EINVAL；保留已有路径/权限/跨文件系统校验 |
| 完整度判断 | pidfd_open、rseq 仍返回 ENOSYS；getrusage 返回全零；msync 依赖其共享页模型 | 有入口不代表完整语义；应以返回值、数据、偏移、错误、并发和持久化检查判断 |
| 子进程等待 | waitid 支持基本选择和 WNOWAIT，但返回原生 siginfo_t、持有裸 PCB，未采用当前独占回收协议 | 使用 Linux x86_64 的 128 字节 siginfo，独占声明保护复制/回收，WNOWAIT 和 EFAULT 均归还声明 |
| pidfd | pidfd_open 是 ENOSYS 桩 | 增加真实 FD、CLOEXEC、NONBLOCK、退出 poll 和 P_PIDFD 等待；不保留裸 PCB |
| 调度策略 | 已有优先级上下界；设置策略只接受 OTHER/0，并借用目标 PCB | 增加 144/146/147；读取用户参数使用分页复制，目标查询在锁内完成；没有模拟实时调度成功 |
| 闹钟与信号等待 | alarm/setitimer 使用进程定时状态和 tick 扫描 | 参考其进程级设计，补充一次性 alarm 与 rt_sigsuspend；保留现有防丢唤醒及临时掩码恢复协议，尚未实现 setitimer/POSIX timers |

后续值得单独移植的是 timerfd/signalfd 的完整对象实现及配套测试；它们依赖
`code-cube` 的 anonfs 设计，本次没有引入这套结构变化。

## 已修改的 syscall 行为

- `lseek`：SEEK_HOLE 正确更新共享偏移；拒绝 O_PATH 和超出有符号 off_t 的结果；失败保持偏移。
- `ftruncate`：负长度返回 EINVAL，只读描述符返回 EINVAL，O_PATH 返回 EBADF，拒绝不适用的节点。
  保留 memfd 的特殊节点表示，缩短文件不改变当前偏移。
- `fsync` / `fdatasync`：拒绝管道等不适用对象；后端同步期间一直使用同一个保留的打开文件对象。
- `fadvise64`：校验负偏移/负长度、advice、O_PATH 和管道/套接字。合法 advice 仍是可忽略的性能建议。
- `sync_file_range`：校验负数、溢出和未知标志；flags=0 不触发刷新；有刷新标志时保持同一 FD 引用。
- `renameat2`：添加 Linux x86_64 编号 316、双方分发器、阻塞文件调用分类和用户头文件声明。
- `getcwd`：原始 syscall 返回包含 NUL 的字节数；容量不足返回 ERANGE，不截断写入。

已知界限：SEEK_DATA/SEEK_HOLE 仍使用“整个文件为数据、文件尾为洞”的模型；
`sync_file_range` 仍使用整个文件的同步刷新，没有异步范围回写队列；`fdatasync` 复用 fsync；
renameat2 的 NOREPLACE/EXCHANGE/WHITEOUT 仍返回 EOPNOTSUPP，未用有竞争窗口的预查询模拟原子操作。

## 使用现有检测器

直接增强用户提供的 `linux_abi_detector.c`。保留原有 syscall 专用参数、fork 隔离、超时、
namespace/cgroup 和 Markdown/JSON 输出，新增固定清单与文件系统范围，便于没有编译器的来宾运行。
六个文件语义探测的共享实现位于 `tests/linux_abi_fs_contracts.h`，检查数据回读、
文件大小、偏移和指定 errno；“仅返回成功”不能通过这些检查。

在仓库根目录编译并运行：

```sh
clang -std=gnu11 -O2 -Wall -Wextra -Werror linux_abi_detector.c -o /tmp/linux-abi-detector
/tmp/linux-abi-detector --fs --strict --syscalls tests/fixtures/linux_abi_fs_x86_64.txt \
    --json --summary /tmp/linux-abi-summary.md > /tmp/linux-abi-report.json
```

`tests/fixtures/linux_abi_fs_x86_64.txt` 固定选取 88 个文件系统 syscall。
`--strict` 在存在未通过项目、临时文件检查失败或摘要写入失败时返回非零；普通模式保留报告用途的退出行为。
JSON 中每项新增 `detail`，给出语义失败阶段、实际返回值和 errno。

也可以在 Linux 上导出同一套头文件的清单，再把 ELF 和清单复制到两个来宾：

```sh
/tmp/linux-abi-detector --fs --export-syscalls /tmp/linux-abi-syscalls.txt
```

`--syscalls` 校验清单架构、位数、重复编号/名称及格式，免去运行时调用 cc 枚举头文件。
它仍需在构建时提供原程序使用的 Linux UAPI 头文件和 libc。清单是可信测试输入，
格式检查不证明人为填写的名称和编号对应正确。

跨系统运行可使用 `-static` 编译，但包含的 libc 也必须符合来宾 CPU 能力。
原先本机 libc.a 的 AVX 初始化触发 SIGILL；增加下述 XSAVE 支持后，同一工具链生成的检测器已在来宾运行。
仅给源文件增加 `-mno-avx` 无法改变预编译 libc.a；旧 CPU 仍需使用合适的基线 libc/toolchain。

路径用例会在目标调用后立即保存 errno，清理临时文件不再覆盖 ENOSYS；
目标返回成功但检查不符时返回 EIO，并记录 call/verify 阶段。已有历史报告不追改数字。

## waitid 与 pidfd_open

Linux x86_64 编号 247、434 已加入产品/公共分发器及双方头文件。
waitid 支持 P_ALL、P_PID、P_PGID（含 id=0）、P_PIDFD，WEXITED、WNOHANG 和 WNOWAIT。
返回 CLD_EXITED/CLD_KILLED、PID、UID 和退出码/信号；所有用户复制均在自有声明保护下、锁外进行。
并发 wait4/waitid 不能重复领取同一子进程，WNOWAIT 不移除退出消息，复制失败仍可重试。

pidfd_open 接受 flags=0 或 PIDFD_NONBLOCK；FD 总带 CLOEXEC。
它通过现有 FdOperation/VFS 机制参与 close、dup、fork/exec 及退出清理，
进程退出后可读就绪，回收后另有 HUP。读取、写入 pidfd 本身返回 EINVAL。
P_PIDFD 等待保留打开文件引用，FD 关闭/复用不能改变等待对象；非阻塞、未退出时返回 EAGAIN。
当前 alloc_pid 单调分配、不重用 PID，描述符只保存这个稳定身份并在锁内查询进程表。
未来若加入 PID 重用，必须先加入代际标识，不能直接继续使用这个约定。

参考 code-cube 增加独立 pgid/sid 和创建/派生时继承，修正 setpgid 错误改写 PID 的行为。
这不是完整 Linux 作业控制：停止/继续事件尚未排队，waitid 目前只报告退出事件；
rusage 的 144 字节结果初始化为零，尚无资源统计；setpgid 尚未实现子进程 exec 后的 EACCES 检查。
PIDFD_THREAD、pidfd_send_signal、pidfd_getfd 等其他 pidfd 调用不在本次范围。

## 调度策略查询和设置

KWin 日志中的 144 为 sched_setscheduler，147 为 sched_get_priority_min；同时补充
146 sched_get_priority_max，产品/公共内核分发、声明和 XAPI 编号同步。
FIFO/RR 返回 Linux 优先级范围 1–99，OTHER/BATCH/IDLE/DEADLINE 返回 0，未知策略返回 EINVAL。
范围查询不代表内核已经实现对应调度策略。

设置策略时检查 PID、用户指针、策略和优先级组合；当前进程/线程的 OTHER/0 请求成功。
有效的实时请求返回 EPERM，BATCH/IDLE 返回 EOPNOTSUPP，DEADLINE 以及 RESET_ON_FORK 标志未实现。
其他存在的目标返回 EPERM，缺失目标返回 ESRCH；不在解锁后保留目标 PCB。
这消除了未知 syscall，但没有证据表明这两项缺口导致了 Qt 的空指针读取。

## alarm、信号等待与 unknown 日志

诊断镜像串口日志的 4651 条 `Unknown syscall index:` 主要来自同一个
`rt_sigsuspend(130)` 循环，前面还出现 `timer_create(222)`、`alarm(37)`。
应用日志仅有 core 探针 begin；Plasma 尚未启动。这次阻塞发生在诊断脚本新增的
GNU timeout：POSIX 定时器失败后回退 alarm，再等待信号。分拆成三次写入的旧日志
还发生严重穿插和丢记录，不能把保留的行数当作全部 syscall 调用次数。

新增 alarm(37)、rt_sigsuspend(130)，同步产品/公共分发器、内核声明、XAPI 编号及
阻塞调用分类。alarm 使用 PCB 尾部的进程级一次性定时状态；fork 清零、exec 保留。
CPU 数组下标 0 在保存入口 FPU 后扫描到期进程，即使用户进程全部等待也能发布 SIGALRM。
进程表锁保护 PCB 生命周期，闹钟锁串行化设置/取消/取走到期状态，再经线程队列及
目标运行队列唤醒；IRQ 路径不分配内存或执行用户 handler。扫描开销与进程数成正比。
剩余秒数按 Linux 的取整行为返回，非零不足一秒不返回零，并防止 deadline 相加溢出。

rt_sigsuspend 严格接受 8 字节内核 sigset，经分页复制后设置临时掩码；
使用现有 scheduler_wait_event 在运行队列锁内复查信号，避免提前唤醒丢失。
SIG_IGN 和默认忽略的信号不让等待错误返回。-EINTR 返回路径先使用临时掩码投递 handler，
由信号帧/rt_sigreturn 恢复原掩码，不能在投递前提前重新屏蔽该信号。

同时修正进程组信号：匹配 pgid 而非 PID，支持 kill(0, sig)、kill(-pgid, sig) 及
sig=0 查询；正 PID 发送在进程表锁内完成，不保留解锁裸 PCB。
kill(-1, sig) 仍返回 ENOSYS，完整作业控制及 Linux 权限语义未在此扩展。
timer_create(222)、setitimer/getitimer 仍未实现；222 保持真实 ENOSYS，GNU timeout 可走回退路径。
进程信号仍沿用现有首个活线程的投递选择，尚无 Linux 的进程共享 pending 队列及
多线程屏蔽掩码变化后的重新分配；本次闹钟探针和 timeout 使用单线程等待。

unknown 日志现在每条包含 nr、PID、TID、task、count、scope，并使用一次格式化写入。
编号 0–1023 独立计数，只输出第 1、2、4、8… 次；其他编号共享 scope=other 的有界计数桶。
限流不改变返回值，也不代表接口已兼容。

`tests/test_signal_wait_alarm.py` 提取真实生产 handler，覆盖闹钟替换/取消/取整、
并发到期只发送一次、阻塞唤醒、临时 mask、忽略信号及进程组信号。
`tests/test_unknown_syscall.py` 验证双方 default 分发仍返回 ENOSYS，
四线程 4096 次相同调用生成 13 条完整记录且计数准确。
`tests/linux_signal_wait_probe.c` 可独立编译，检查真实 Linux ABI 的信号帧恢复、
alarm 唤醒、fork/exec 定时器生命周期；宿主对照已通过，来宾结果待人工启动。

## AVX 上下文

BSP/AP 根据 CPUID 统一选择 FXSAVE 或标准 XSAVE；可用时 XCR0=7（x87/SSE/AVX），
仅支持 XSAVE 的 CPU 使用 3，旧 CPU 保留 FXSAVE。每份状态为 832 字节、64 字节对齐。
异常、syscall、调度入口先由汇编保存，再调用 C；嵌套入口各自拥有状态。
fork/clone 复制实时入口状态，新建/exec 用户线程从干净状态开始。
Linux 信号帧导出完整扩展状态，sigreturn 校验长度、magic、特性位和保留字节后恢复。
AVX-512/AMX 未启用；MXCSR 目前使用保守掩码 0xffbf，不承诺 DAZ 位的完整行为。

2026-12-06 的实际来宾结果：

| 产物 | 结果 | 范围 |
| --- | --- | --- |
| `out/avx-context-smp4-linux/report.json` | PASS | 四核，YMM0–15、x87 控制字/MXCSR、syscall/DF、缺页、睡眠、timer、signal、fork、clone |
| `out/avx-context-smp1-final/report.json` | PASS | 单核，同组用例 |
| `out/avx-context-legacy/report.json` | SKIP | qemu64 成功启动并报告 AVX 不可用；不是完整旧 CPU SIMD 保存运行测试 |

这些 AVX 运行早于后续 getcwd/waitid/pidfd 改动，具体内核及探针哈希保存在各报告内。

## 回归与来宾验证

```sh
python3 -m unittest discover -s tests -p test_fs_syscall_contract.py -v
python3 -m unittest discover -s tests -p test_linux_abi_detector.py -v
python3 -m unittest discover -s tests -p test_fd_lifetime.py -v
python3 -m unittest discover -s tests -p test_file_io_scope.py -v
python3 -m unittest discover -s tests -p test_getcwd.py -v
python3 -m unittest discover -s tests -p test_pidfd_waitid.py -v
python3 -m unittest discover -s tests -p test_sched_policy.py -v
python3 -m unittest discover -s tests -p test_signal_wait_alarm.py -v
python3 -m unittest discover -s tests -p test_unknown_syscall.py -v
python3 -m unittest discover -s tests -p test_fpu_entry.py -v
python3 -m unittest discover -s tests -p test_fpu_signal.py -v
python3 -m unittest discover -s tests -p 'test_syscall_*.py' -v
./ninja -f build.ninja all -j4
```

内核回归提取实际生产 handler，在可观察的后端接缝上运行 ASan/UBSan；
覆盖错误路径不调用后端、后端错误透传、FD 引用保持、偏移和 memfd 特殊节点。
检测器回归另外验证真实 Linux 的六项语义、伪造成功返回不能通过、ENOSYS 不被清理覆盖和清单拒绝规则。

`tests/run_linux_abi_qemu.py` 使用构建好的生产内核/模块和单独新建的 ext4 镜像，
只在该镜像中替换 login 为诊断启动器。不会覆盖正式 XJ380.img。
需主机构建工具、e2fsprogs、mtools、sgdisk、QEMU 和 OVMF.fd。

```sh
python3 tests/run_linux_abi_qemu.py --artifact-dir out/linux-abi-smp4 --smp 4
python3 tests/run_linux_abi_qemu.py --artifact-dir out/linux-abi-smp1 --smp 1
# 指定适用于来宾的静态 Linux C 编译器：
python3 tests/run_linux_abi_qemu.py --artifact-dir out/linux-abi-musl --cc /path/to/musl-gcc --smp 4
# 完整文件系统清单用于观察现有缺口，不要求所有 88 项通过：
python3 tests/run_linux_abi_qemu.py --artifact-dir out/linux-abi-full --full-fs
# AVX 的 Linux ELF 上下文往返及旧 CPU 启动路径：
python3 tests/run_linux_abi_qemu.py --artifact-dir out/avx-new-smp4 --avx --smp 4
python3 tests/run_linux_abi_qemu.py --artifact-dir out/avx-new-legacy --avx --cpu qemu64 --expect-no-avx
```

产物目录必须不存在；默认要求本次相关的八项文件 syscall 全部通过。
报告记录内核、检测器和清单 SHA256、SMP 配置及串口日志。报告完成后由宿主终止 QEMU，
不能据此宣称来宾正常关机或断电持久化已验证。

2026-12-06 已完成宿主 Linux 文件系统基准 **88/88**，以及实际四核来宾
`out/linux-abi-fs-smp4-final/report.json`：**61 通过、4 失败、23 未支持，共 88 项**。
该次失败项为 link、linkat、mknod、mknodat；其 fixture 位于 /tmp，不能据此认定 ext4 硬链接失败。
该报告早于路径清理 errno 修复，mknod/mknodat 的 ENOENT 分类需要用新检测器重跑确认，
并且不包含后来加入的进程 syscall。原始报告和哈希保留不变。
这些数字仅针对固定清单的所选用例，不是总体 Linux 兼容率或两个分支的实测排名。

比较分支时必须保持同一 ELF、同一清单、同一参数、同等权限、文件系统和资源配置。
blocked、unsupported、not_tested 需要分别解释，分母保持固定。
这套测试不能替代应用回归、并发压力、完整稀疏文件或崩溃恢复测试。
