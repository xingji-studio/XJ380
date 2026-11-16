# OpenJDK 17 首轮运行配置

本配置用于在 XJ380 的 Linux 兼容层中运行命令行 Java。固定包为 Eclipse Temurin
OpenJDK **17.0.21+9 / Linux x64 / HotSpot / glibc**，下载地址、源码版本及 SHA-256
见 `tools/jdk_runtime.lock.json`。JDK 是独立的用户态程序，未将其实现链接进内核或 XAPI。
原包的 `legal`、`notice`、源码包等内容随 JDK 保留；分发时仍需履行所选包的许可义务。

## 安装与启动

在 Linux x86_64 构建主机执行：

```sh
python3 tools/jdk_runtime.py fetch
python3 tools/gen_ninja.py --out build.ninja
./ninja -f build.ninja all -j8
IMAGE_JDK17=1 ./ninja -f build.ninja vdisk
```

若需要保留现有主镜像，可指定独立输出和 staging 目录：

```sh
IMAGE_JDK17=1 VDISK_IMAGE=out/XJ380-jdk17.img \
    VDISK_ROOT=/tmp/xj380-jdk17-root ./ninja -f build.ninja vdisk
DEBUG=0 KVM=0 SUDO=0 VDISK_IMAGE=out/XJ380-jdk17.img ./ninja -f build.ninja justrun
```

下载缓存默认为 `Bf/jdk-cache`，可用 `JDK_CACHEDIR` 指定；普通镜像构建不自动下载 JDK。
`IMAGE_JDK17=1 ./ninja prepare` 也会准备固定包。`IMAGE_JDK17` 默认关闭，开启后原生镜像、
完整镜像和安装器的公共系统 staging 路径均安装相同版本。

在系统的兼容终端中执行：

```sh
java17 -version
java17 -cp /apps/java HelloWorld
```

HelloWorld 的源码和 class 安装在 `/apps/java`。打包时用已校验的同一份 JDK 在构建主机上
编译 class；客体测试在 XJ380 内启动 JVM 执行它，主机 Java 的输出不计入运行验收。
安装清单为 `/system/licenses/jdk17/MANIFEST.json`，包括 JDK、兼容库、启动脚本和示例的哈希。

## 显式兼容配置及边界

`/usr/bin/java17` 显式加载 `/usr/lib/jvm/jdk-17/xj380/libxj380jdk17.so`，随后执行
未经修改的 `/usr/lib/jvm/jdk-17/bin/java`。它使用解释执行、Serial GC、16–128 MiB 堆，
关闭 CDS、性能数据、压缩对象/类指针、容器探测，并启用 headless 模式。
这些是首轮诊断和运行参数，不代表其他配置已获得验证。

当前 ext4 不支持通用 `MAP_SHARED`。JDK 的 libjimage 对 `lib/modules` 使用只读共享映射，
因此兼容库在内核返回 `EOPNOTSUPP` 时，仅对以下请求改用 `MAP_PRIVATE`：

- FD 的实际路径精确等于 `/usr/lib/jvm/jdk-17/lib/modules`。
- 权限精确为 `PROT_READ`，文件偏移为零，且为文件共享映射。

模块镜像在 JVM 生命周期中必须保持不变。其他文件、可写映射、匿名映射及非零偏移不会回退；
本适配没有提供共享映射一致性或写回功能。不要在全局 `ld.so.preload` 或系统环境中启用此库。
直接执行原版 `JAVA_HOME/bin/java` 时，需要自行显式设置同一兼容库和参数。

首轮范围为 `java -version` 和 HelloWorld；JIT、其他 GC、AWT/Swing、JNI、网络框架和长期
多线程负载需要分别扩展验收。用户程序没有设置单实例或启动频率限制。

## 回归

```sh
python3 -m unittest discover -s tests -p test_linux_abi.py -v
python3 -m unittest discover -s tests -p test_jdk_runtime.py -v
python3 -m unittest discover -s tests -p test_thread_preparation.py -v
python3 -m unittest discover -s tests -p test_scheduler_sleep_wake.py -v
python3 tests/run_jdk_qemu.py --artifact-dir /tmp/xj380-jdk17-smoke --cpus 4 --gui-regression
```

客体测试通过生产登录、桌面和 busyterm 启动 Java，使用独立 ext4 镜像；不会覆盖共享
`XJ380.img` 或 `serial.log`。结束后读取客体产生的版本输出、HelloWorld 输出和退出状态，
并保留 `result.json`、串口日志、截图及镜像。`--cpus 1` 可用于单核复核。

## 本轮验收记录（2026-11-16）

QEMU TCG、2 GiB 内存、ext4 系统分区，经过正常密码登录和 busyterm 启动原版 JVM：

| 配置 | `java17 -version` | HelloWorld | Java 退出后的桌面回归 |
| --- | --- | --- | --- |
| 单核 | 17.0.21+9，退出码 0 | `HelloWorld on XJ380`，退出码 0 | 未单独扩展 |
| 四核 | 17.0.21+9，退出码 0 | `HelloWorld on XJ380`，退出码 0 | 第二个终端、控制中心均正常 |

两轮使用相同内核及兼容库；结果从客体磁盘读回。原始记录位于
`/tmp/xj380-jdk17-acceptance-1cpu` 和 `/tmp/xj380-jdk17-acceptance-4cpu`。
交付镜像为 `out/XJ380-jdk17.img`（962 MiB），不包含测试专用账户；验收汇总保存在
`out/jdk17/acceptance.json`，镜像哈希和读回校验保存在 `out/jdk17/image.json`。

全量 `ninja all`、Linux ABI 的 ASan/UBSan 并发测试、5 项 JDK 安装/适配测试、2 项线程
准备/退出测试及 22 项镜像测试通过。调度器休眠/唤醒、CPU 引用和进程退出生命周期回归也已通过。
`test_gen_ninja.py` 有 2 项既有启动画面源码断言失败：
`test_boot_splash_uses_xj380_logo_and_progress_bar` 与
`test_product_boot_splash_precedes_scheduler_and_graphics_takeover`。
它们期待的背景色/进度条坐标字面量在当前分支的 HEAD 中也已不匹配；本轮未改动这些启动画面实现。

本轮内核修复涉及 clone3 栈顶、futex 等待/唤醒和线程退出、Linux 信号帧/FPU 上下文及用户态
异常递交、getcpu 和 CPU affinity 返回值。原生 XAPI 的信号帧及 CPU 汇编布局保持原有 ABI。
