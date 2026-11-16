# Node.js 24 Linux 兼容运行配置

本配置安装原版 **Node.js 24.22.3 / Linux x64 / glibc**，使用默认 V8 JIT。
二进制包、源码版本、SHA-256，以及独立用户态的 libstdc++、libgcc 包身份见
`tools/node_runtime.lock.json`。Node、npm 文件和上游 LICENSE 保留原样；运行库的包元数据和
GCC Runtime Library Exception 随镜像保留。它们没有链接进内核或 XAPI。

## 准备与镜像

在 Linux x86_64 构建主机执行：

```sh
python3 tools/node_runtime.py fetch
python3 tools/gen_ninja.py --out build.ninja
./ninja -f build.ninja all -j8
IMAGE_NODE24=1 VDISK_IMAGE=out/XJ380-node24.img \
    VDISK_ROOT=/tmp/xj380-node24-root ./ninja -f build.ninja vdisk
```

`IMAGE_NODE24` 默认关闭，启用后公共系统 staging 同时覆盖原生镜像、完整镜像和安装器系统根。
`IMAGE_NODE24=1 ./ninja prepare` 也会准备固定包。普通镜像构建不会下载替代版本，缺包或哈希不符
会中止。Node 缓存默认在 `Bf/node-cache`，可用 `NODE_CACHEDIR` 指定；运行库缓存沿用
`XBPS_CACHEDIR`，默认在 `Bf/xbps-cache`。

安装目录为 `/usr/lib/nodejs/node-24`，`/usr/bin/node` 和 `node24` 都指向其中的原版二进制。
清单为 `/system/licenses/nodejs24/MANIFEST.json`。依赖校验复用镜像内的 ELF 解析器，检查解释器、
递归 `DT_NEEDED` 和符号版本；不使用主机 `ldd`、loader cache 或主机 Node 代替客体验证。

在兼容终端中执行：

```sh
node --version
node -e 'console.log("Node.js on XJ380")'
mkdir -p /tmp/node24-demo
node /apps/nodejs24/smoke.js /tmp/node24-demo
node /apps/nodejs24/http.js /tmp/node24-demo manual-demo
```

HTTP 示例监听 TCP 18080。请求返回 Node 版本、调用时传入的标记、路径和请求次数；请求
`/shutdown` 会向进程发送 SIGTERM，由 Node 信号处理器关闭服务后退出。
从 QEMU 主机访问时需要配置端口转发；下面的自动验收会设置独立的本机端口并检查真实响应。

## 客体验收

```sh
python3 tests/run_node_qemu.py --artifact-dir /tmp/xj380-node24-check-1cpu \
    --cpus 1 --timeout 300 --gui-regression
python3 tests/run_node_qemu.py --artifact-dir /tmp/xj380-node24-check-4cpu \
    --cpus 4 --timeout 300 --gui-regression
```

测试使用独立 ext4 镜像、生产登录、桌面和 busyterm。它不会覆盖共享 `XJ380.img`、
`serial.log` 或真实账户。Node 通过实际 Bash 会话运行，stdout/stderr、状态和测试文件在 QEMU
退出后从客体磁盘读回。目录中保留镜像、串口日志、截图、HTTP 响应和 `result.json`。

检查内容：

- 原版 Node 版本及各程序退出码。
- 默认参数执行脚本，检查计算、Promise、定时器、异步 UTF-8 文件读写、安全随机数和 SHA-256。
- 再以只增加 `--trace-opt --trace-deopt` 的参数执行同一脚本，要求实际运行的 `xj380HotLoop`
  出现完成优化记录。仅标记、排队、开始编译或其他方法不能通过。
- 主机通过 QEMU 转发向客体发起八个请求，最多四个并发，再请求关闭服务。九个响应的随机标记、
  路径、版本和计数必须正确，客体退出码及保存的最终计数也必须吻合。
- `--gui-regression` 在 HTTP 仍运行时，通过正常终端菜单和键盘命令启动第二个 busyterm，
  打开控制中心，然后继续请求并关闭 HTTP 服务。

测试入口不设置 `--jitless`、`--single-threaded`、自定义堆上限或全局 preload，也没有给用户应用
设置单实例或启动频率限制。测试 `.bashrc` 的一次执行标记只防止第二个验证终端覆盖本轮结果。

## 内核适配与范围

本轮根据客体实际失败修复了 eventfd/eventfd2、低地址 mmap 提示及固定匿名映射的懒分配、
statx 的 AT_EMPTY_PATH、accept4，以及当前线程/进程的 SCHED_OTHER 调度查询。
epoll 等待持有 FD 操作引用，使用观察列表的值快照；VFS 回调、用户复制和内存申请均在观察列表
自旋锁外进行。现有 VFS 通过短周期休眠后重查就绪状态，没有改变模块回调 ABI。

这不是完整 Linux ABI 或完整 npm 生态验收。io_uring 仍返回 ENOSYS，允许 libuv 使用已有回退；
inotify/fs.watch、临时 epoll 信号掩码、完整边沿触发语义、跨进程 FD 共享语义、npm 安装脚本、
原生扩展、DNS/HTTPS、大型工程和长期内存压力需要后续分别验证。
现有 madvise 尚未提供完整页面丢弃/回收语义，本轮没有扩大其能力。

## 主机回归

```sh
PYTHONPATH=tests python3 -m unittest test_node_runtime test_node_qemu test_eventfd test_epoll test_mmap_hint \
    test_statx test_accept4 test_linux_abi test_elf_loader test_fd_lifetime test_newfstatat \
    test_thread_preparation test_scheduler_sleep_wake test_terminal_runtime test_file_io_scope \
    test_linux_trace test_jdk_runtime test_jdk_qemu -v
```

新增 syscall 测试执行生产实现，并使用 ASan/UBSan 的受控内存、锁和 FD 适配器检查并发、
计数溢出、无效用户指针、地址冲突、非阻塞标志发布和错误清理。

## 验收记录（2026-11-16）

隔离构建以父仓库 `2595452c`、内核 `3a91d38` 为基线，加上本轮 Node 适配完成验证。
单核、四核使用同一内核，SHA-256 为
`ec5b26a27d6c2e757d1f7883fc5077d47c30b62bde32983a518a3fd492da4ba1`。
原版 Node 二进制 SHA-256 为
`a7ec1b37e6ff9d187e4198c5b6df9a4eb1c74dd31804fb3bac55cc4ceca1ac01`。

| 配置 | 默认脚本与异步 I/O | 已执行函数的 TurboFan 优化记录 | 宿主到客体 HTTP | HTTP 运行时桌面回归 |
| --- | --- | --- | --- | --- |
| 单核 | PASS，stderr 为空 | PASS | 九个响应及退出均通过 | 第二个 busyterm、控制中心正常 |
| 四核 | PASS，stderr 为空 | PASS | 九个响应及退出均通过 | 第二个 busyterm、控制中心正常 |

同一内核另通过四核 OpenJDK 17 mixed mode、HelloWorld 及 C1/C2 JIT 回归。
发布镜像的 GPT 和 ext4 检查通过，读回的 Node、内核及依赖闭包与验收一致，且没有测试账户。
本轮没有进行性能测量或长期服务器压力验收。

新增十项主机回归通过。较宽的原有测试组中，两个启动画面的源码字面量断言和构建保护测试的
四个失败均已在未修改 HEAD 上复现：后者的临时项目未复制生成器需要的 `gen_i18n` 模块。
这些既有失败与本轮成功的 `ninja all`、Node 和 JDK 客体验收分别记录。
