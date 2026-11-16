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

## npm 纯 JavaScript 包

原版运行包自带 **npm 11.19.1**，`npm`、`npx` 保持上游脚本和内容不变。
原生镜像的终端运行包补充 `/usr/bin/env`（已有的独立 BusyBox）和 `/bin/sh`（已有的 Bash），
供 npm 的 shebang 和生命周期脚本使用。已有发行版提供的命令保持原路径；运行包校验同时检查
npm/npx 清单、`env` 和 `sh` 的客体 ELF 依赖。

在兼容终端的可写用户目录内执行，目标目录应当尚不存在：

```sh
busybox cp -R /apps/nodejs24/npm "$HOME/npm-demo"
cd "$HOME/npm-demo"
export XJ380_NPM_RUN_ID=manual-npm-demo
npm --version
npm install --save-exact is-number@7.0.0 picocolors@1.1.1 --no-audit --no-fund
npm run verify
```

示例检查两个安装包的实际行为和版本，并生成 `npm-result.json`。`preverify`、`verify`、
`postverify` 经 npm 和 `/bin/sh` 依次启动，顺序写入 `lifecycle.txt`。包分别使用 MIT 和 ISC
许可证；npm 安装时保留各自的 LICENSE，未将它们链接进内核或原生应用。

如果所在网络需要代理，可设置可从客体访问的 `HTTP_PROXY`、`HTTPS_PROXY`。
QEMU user networking 中主机回环地址对应 `10.0.2.2`；例如主机代理监听 7890 时：

```sh
export HTTPS_PROXY=http://10.0.2.2:7890
export HTTP_PROXY="$HTTPS_PROXY"
```

代理只提供 HTTP CONNECT 通道，registry 仍为 `https://registry.npmjs.org/`，不关闭 TLS 校验。
不需要代理时不设置这些变量；镜像没有内置测试环境的代理地址。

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

npm 验收同时运行上述 Node、JIT、HTTP 和桌面回归：

```sh
python3 tests/run_npm_qemu.py --artifact-dir /tmp/xj380-npm24-check-1cpu \
    --cpus 1 --timeout 600 --gui-regression
python3 tests/run_npm_qemu.py --artifact-dir /tmp/xj380-npm24-check-4cpu \
    --cpus 4 --timeout 600 --gui-regression
```

需要代理的环境给命令增加 `--proxy-url http://10.0.2.2:7890`。验收额外要求：

- `npm --version`、网络探针、安装、`npm run verify` 的退出码均为 0。
- libc `dns.lookup` 和 c-ares `dns.resolve4` 均成功，HTTPS 返回 200 且 `socket.authorized` 为 true。
  代理模式仅为网络探针使用 Node 自带的 `--use-env-proxy`；默认 V8 JIT 保持启用。
- 项目初始没有 `node_modules`、lockfile 或 npm 缓存。安装从官方 registry 获取两个固定版本，
  每个 tarball 都必须有对应的 `GET 200 ... (cache miss)` 日志。
- 读回客体生成的 lockfile，逐包校验版本、官方 URL 和预先核对的 SHA-512 SRI；检查实际包 API、
  三个生命周期阶段的顺序、完整 stdout 和本次运行的随机标记。安装日志允许正常的 npm notice。

包身份来源为官方 registry 的
[is-number 7.0.0](https://registry.npmjs.org/is-number/7.0.0) 和
[picocolors 1.1.1](https://registry.npmjs.org/picocolors/1.1.1) 元数据。验收不会在主机预装包、
预填 npm 缓存、提供 registry 替身或用主机 Node 输出代替客体结果。

## 内核适配与范围

本轮根据客体实际失败修复了 eventfd/eventfd2、低地址 mmap 提示及固定匿名映射的懒分配、
statx 的 AT_EMPTY_PATH、accept4，以及当前线程/进程的 SCHED_OTHER 调度查询。
epoll 等待持有 FD 操作引用，使用观察列表的值快照；VFS 回调、用户复制和内存申请均在观察列表
自旋锁外进行。现有 VFS 通过短周期休眠后重查就绪状态，没有改变模块回调 ABI。

后续 npm 验收补齐了 Linux 客体 `uname` 身份（静态 glibc 要求至少 3.2），以及子进程成为僵尸后
向当前 Linux 父进程发送 `SIGCHLD`。父进程通过进程列表锁保留，IPC 分配失败仍能发送信号；
原生父进程的通知方式保持不变。

fork/dup 的可定位文件共享私有的文件偏移状态。读、写、向量 I/O、目录遍历、lseek、sendfile、
copy_file_range 使用可抢占的偏移事务；pwrite 保留原偏移。双文件事务同时取得两个偏移的所有权，
不会持有一个偏移等待另一个。FD 操作引用保留句柄和状态，线程完全离开 CPU 后，回收路径清理
其遗留偏移所有权，再释放引用及 TCB。FD 结构和文件系统/模块回调 ABI 没有改变。
fork 在短锁内捕获一组 FD 操作引用，再在创建者自旋锁外复制描述符，失败时回收所有准备对象。

这不是完整 Linux ABI 或完整 npm 生态验收。io_uring、pwritev 仍允许 libuv 使用 ENOSYS 回退；
inotify/fs.watch、临时 epoll 信号掩码、完整边沿触发语义、共享文件状态标志、第三方安装钩子、
原生扩展、大型工程和长期内存压力需要后续分别验证。
现有 madvise 尚未提供完整页面丢弃/回收语义，本轮没有扩大其能力。

## 主机回归

```sh
PYTHONPATH=tests python3 -m unittest test_node_runtime test_node_qemu test_eventfd test_epoll test_mmap_hint \
    test_statx test_accept4 test_linux_abi test_elf_loader test_fd_lifetime test_npm_qemu \
    test_process_exit_lifetime test_newfstatat test_message_queue \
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

### npm 验收补充（2026-11-16）

以已验证的 Node 本地提交（父仓库 `3981ea62`、内核 `41a3a7a`）为基线，在独立工作目录完成。
单核、四核均通过空缓存的两个包联网安装、三个 `npm run` 阶段、完整输出和 lockfile/SRI 核对，
并通过默认 JIT、九次 HTTP 请求、第二个 busyterm 和控制中心回归，普通程序 stderr 为空。
本次网络必须使用现有主机的 HTTP CONNECT 代理：主机和客体的直连均超时，未将该环境问题
改为内核 DNS 特例或关闭证书验证。两条 DNS API 使用镜像默认的 `223.5.5.5`，HTTPS 证书验证通过。

两种 CPU 配置的内核 SHA-256 均为
`4bb935c917d52ebb66095b50b93852e1ca7bc556135053064450ba4f66c85e10`，
原版 Node 二进制哈希与前述记录一致。干净发布镜像为 `out/XJ380-node24-npm.img`，
汇总证据在 `out/npm24/acceptance.json`，不包含测试账户或预装的测试依赖。

44 项相关主机回归及 3 项消息队列回归通过，包含生产代码的共享偏移、并发写入、定位 I/O、
fork 快照、FD 关闭/复用、分配失败、遗留所有者清理和子进程通知的 ASan/UBSan 检查。
另检查的旧 VFS/procfs 提取式测试缺少 WSOD 所需的任务类型/声明，在未修改的 Node 基线上
同样不能编译；基线日志和新增 API 的测试适配随诊断记录保留。
合入共享工作区并保留已有的 WSOD 测试适配后，完整 `ninja all` 成功，另通过 20 项相关回归和
12 项 VFS/卸载回归；未覆盖共享 `XJ380.img` 或改动其他任务的代码。
合并后的主工作区也通过四核完整 QEMU 验收，内核 SHA-256 为
`895a40042acd862298371fb8e2a7cb13710a6fc001618d6fefec560aa341bbc5`，
证据保存在 `out/npm24/integrated-4cpu`。该构建包含主工作区已有的并行修改，独立发布镜像仍使用
上面单核、四核共同验收的固定分支内核。
