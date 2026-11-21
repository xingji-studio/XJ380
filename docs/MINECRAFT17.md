# Minecraft Java 服务端

目标是在 XJ380 的 Linux 兼容层内用开启 JIT 的原版 OpenJDK 17 运行原版 Minecraft
Java 服务端，并让宿主机的同版本正版客户端加入和正常游玩。首轮固定 Minecraft
**1.20.4**；安装包 URL、长度、SHA-1 和 SHA-256 见 `resources/minecraft17/runtime.lock.json`。
客户端和服务端版本必须一致。

## 可选安装

```sh
python3 tools/jdk_runtime.py fetch
python3 tools/minecraft_runtime.py fetch
python3 tools/gen_ninja.py --out build.ninja
./ninja -f build.ninja all -j8
IMAGE_MINECRAFT17=1 VDISK_IMAGE=out/XJ380-minecraft.img \
    VDISK_ROOT=/tmp/xj380-minecraft-root ./ninja -f build.ninja vdisk
```

`IMAGE_MINECRAFT17` 默认关闭，开启时同时安装固定的 JDK 配置和未经修改的官方服务端
JAR。`IMAGE_MINECRAFT17=1 ./ninja prepare` 准备同一份缓存；Minecraft 缓存默认为
`Bf/minecraft-cache`，可用 `MINECRAFT_CACHEDIR` 改变位置。镜像和安装器使用公共的系统
staging 入口。安装本身不会创建世界、接受条款或启动服务器。

Minecraft 是独立用户态软件，不链接进内核、模块或 XAPI。软件条款和来源见
`resources/minecraft17/SOURCE.md`；官方 JAR、客户端账户、世界和玩家数据均不提交到 Git。

## 在 XJ380 内运行

为虚拟机分配至少 4 GiB 内存，在兼容终端的用户目录中创建独立实例。阅读并接受
[Minecraft EULA](https://www.minecraft.net/en-us/eula) 后，在该实例内保存 `eula=true`：

```sh
mkdir -p minecraft-1.20.4
cd minecraft-1.20.4
printf 'eula=true\n' > eula.txt
minecraft17 "$PWD"
```

`minecraft17` 以原版 JAR 的 `nogui` 模式运行，使用既有 `java17` 显式兼容配置，默认
`-Xms512m -Xmx2g`，保持默认 JIT。可通过 `MINECRAFT_MAX_HEAP` 设置最大堆；额外 JVM
参数可使用 JDK 支持的 `JDK_JAVA_OPTIONS`。当前兼容配置和限制见 `docs/JDK17.md`。

实例中的 `server.properties`、`eula.txt`、`libraries`、`versions`、日志、世界与玩家数据
均留在用户目录。原版服务器启动时自行解包其内置库。新世界首轮可采用
`view-distance=4`、`simulation-distance=4` 和 `max-players=4`。
保持 `online-mode=true`，并确保客体能访问正版登录验证服务。该原版服务端的认证库
显式使用直连，通用 Java `https.proxyHost`、`https.proxyPort` 参数不会代理这些请求。
无法直连时，需要在客体网络路径上提供转发，并保留 TLS 证书验证。

## 宿主机连接

服务端默认监听 TCP 25565。QEMU 用户网络的本机转发配置示例：

```text
-m 4096 -netdev user,id=net0,hostfwd=tcp:127.0.0.1:25565-:25565 -device e1000,netdev=net0
```

确认服务端输出 `Done (...)! For help, type "help"` 后，在宿主机的官方启动器中创建
独立的原版 1.20.4 配置，选择独立游戏目录，在多人游戏中连接 `127.0.0.1:25565`。
WSL 与 Windows 的网络模式可能影响本机转发地址，需要从运行客户端的宿主机验证连通性。

本机诊断使用 QEMU 的 `guestfwd` 将两个认证域名的 TLS 字节流送入宿主机的 HTTP CONNECT
代理。对应域名的地址覆盖仅写入独立测试镜像；原版 JAR、正版验证和证书校验保持启用，
转发程序不解密或记录登录请求。`guestfwd` 的逐连接命令模式见
[QEMU 文档](https://www.qemu.org/docs/master/system/qemu-manpage.html)。普通可选安装不会
设置这些测试环境的地址覆盖。

服务器控制台输入 `save-all flush` 保存，输入 `stop` 正常退出。重启使用同一个实例
目录；替换启动镜像前应先保存和导出实例数据。

## 验收

完成需要同时取得以下证据：

1. 原版服务端在 XJ380 内开启 JIT，完成普通世界生成并持续运行。
2. 宿主机真实客户端通过正版验证，进入该世界，能够移动及放置、破坏方块。
3. 断开后能重新加入；正常保存和重启服务端后，世界变化和玩家数据仍然存在。
4. 保存服务器日志、JIT 编译记录、客户端画面和重启后的世界文件，修复实际暴露的兼容问题。

目前大堆预检通过：2 GiB 最大堆下保留 1 GiB Java 对象和 128 MiB 直接缓冲区，垃圾
回收后逐页校验正常；编译记录包含 C1 与 C2 机器码。预检程序为
`tests/JavaLargeHeapProbe.java`。原版服务端已完成普通世界生成、保存和正常退出；实际
客户端联机、游玩和重启后的玩家持久性仍在验收中。

单核 TCG 的详细编译日志诊断中，真实客户端已通过正版认证并加入，但首次连接出现
超时，后续运行也触发了原版单 tick 60 秒看门狗。这些记录均为失败，不能作为正常
游玩通过的证据。详细编译日志超过 100 MiB；后续使用默认 JIT、轻量代码缓存统计
和四核配置继续验收，保留原版超时与看门狗设置。

首次启动诊断还暴露了旧 `/tmp` 映射回调的类型错误：把返回 `int` 的通用占位函数转为
返回指针的回调，会将错误码当成地址，使 Netty 本地库加载时的清理误删 JVM 映射。
隔离候选改为返回完整指针宽度的错误；`tests/test_tmpfs_mmap_error.py` 在旧回调上失败、
修复后通过，`tests/linux_tmpfs_mmap.c` 在修复客体内确认映射结果为正确的负错误码。
Minecraft 全部验收通过后才确认该候选用于最终运行。

后续诊断发现 Netty 创建 TCP 通道时需要读取 `SO_SNDBUF`、`SO_RCVBUF`。网络模块现在
返回该后端实际配置的 TCP 容量，发送队列剩余空间不会影响查询结果；没有实现的选项
继续返回错误。回归为 `tests/test_minecraft_socket_buffers.py`，客体系统调用探针为
`tests/linux_minecraft_socket.c`。

内核大块分配重试也需要为新 arena 的元数据预留空间。`tests/test_heap_retry.py` 将
生产分配包装器与项目实际分配器链接，覆盖 64 MiB 的 malloc、realloc、对齐分配和
溢出拒绝；扩展时增加一页元数据余量，保留原有堆上限及 IRQ 保存、恢复规则。
