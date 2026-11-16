# OpenJDK 17 Linux 兼容运行配置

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
IMAGE_JDK17=1 VDISK_IMAGE=out/XJ380-jdk17-jar.img \
    VDISK_ROOT=/tmp/xj380-jdk17-root ./ninja -f build.ninja vdisk
DEBUG=0 KVM=0 SUDO=0 VDISK_IMAGE=out/XJ380-jdk17-jar.img ./ninja -f build.ninja justrun
```

下载缓存默认为 `Bf/jdk-cache`，可用 `JDK_CACHEDIR` 指定；普通镜像构建不自动下载 JDK。
`IMAGE_JDK17=1 ./ninja prepare` 也会准备固定包。`IMAGE_JDK17` 默认关闭，开启后原生镜像、
完整镜像和安装器的公共系统 staging 路径均安装相同版本。

在系统的兼容终端中执行：

```sh
java17 -version
java17 -cp /apps/java HelloWorld
```

在系统内编译源码，再用开启 JIT 的 Java 执行：

```sh
mkdir -p /tmp/hello-classes
javac17 -d /tmp/hello-classes /apps/java/HelloWorld.java
java17 -cp /tmp/hello-classes HelloWorld
```

将现场编译的 class 打包成可执行 JAR，再以默认 JIT 的 `-jar` 方式运行：

```sh
jar17 --create --file /tmp/HelloWorld.jar --main-class HelloWorld \
    -C /tmp/hello-classes HelloWorld.class
java17 -jar /tmp/HelloWorld.jar
```

`jar17` 通过原版 `JAVA_HOME/bin/jar` 创建默认压缩的 JAR，使用 `--main-class` 写入
manifest 的 `Main-Class` 入口。JVM 参数仍通过 `-J` 传递，运行配置与 `javac17` 相同。
参见 [Java 17 jar 文档](https://docs.oracle.com/en/java/javase/17/docs/specs/man/jar.html)。

`javac17` 执行未经修改的 `JAVA_HOME/bin/javac`，通过 `-J` 传入同一套 JVM 参数，
编译器自身及生成 class 的执行均使用默认 mixed mode。参见
[Java 17 javac 文档](https://docs.oracle.com/en/java/javase/17/docs/specs/man/javac.html)。

HelloWorld 的源码和 class 安装在 `/apps/java`。打包时用已校验的同一份 JDK 在构建主机上
编译 class；客体测试在 XJ380 内启动 JVM 执行它，主机 Java 的输出不计入运行验收。
启用 `--javac-probe` 后，测试改为在客体内将源码编译到启动前为空的
`/users/runtimeprobe/javac-out`；未启用 `--jar-probe` 时，以该目录作为后续运行的完整 classpath。
安装清单为 `/system/licenses/jdk17/MANIFEST.json`，包括 JDK、兼容库、启动脚本和示例的哈希。

## 显式兼容配置及边界

`/usr/bin/java17` 显式加载 `/usr/lib/jvm/jdk-17/xj380/libxj380jdk17.so`，随后执行
未经修改的 `/usr/lib/jvm/jdk-17/bin/java`。它不再传入 `-Xint`，使用 HotSpot 默认 mixed mode、
Serial GC 和 16–128 MiB 堆，
关闭 CDS、性能数据、压缩对象/类指针、容器探测，并启用 headless 模式。
这些是当前已验收的运行参数，不代表其他配置已获得验证。需要解释器回归时可显式执行
`java17 -Xint -version` 或 `java17 -Xint -cp /apps/java HelloWorld`。

三个入口都显式设置 `LC_ALL=C.UTF-8`。基础运行时保留同一个已锁定 glibc 包中的
`/usr/lib/locale/C.utf8` 数据，并将其纳入终端运行时文件清单的哈希校验。
JDK 17 的本地文件名编码来自 libc locale；缺少这些数据时会退回 ASCII，导致 javac
扫描中文桌面快捷方式时报 `InvalidPathException`。此修复保留普通的默认 classpath 行为。

当前 ext4 不支持通用 `MAP_SHARED`。JDK 的 libjimage 对 `lib/modules` 使用只读共享映射，
因此兼容库在内核返回 `EOPNOTSUPP` 时，仅对以下请求改用 `MAP_PRIVATE`：

- FD 的实际路径精确等于 `/usr/lib/jvm/jdk-17/lib/modules`。
- 权限精确为 `PROT_READ`，文件偏移为零，且为文件共享映射。

模块镜像在 JVM 生命周期中必须保持不变。其他文件、可写映射、匿名映射及非零偏移不会回退；
本适配没有提供共享映射一致性或写回功能。不要在全局 `ld.so.preload` 或系统环境中启用此库。
直接执行原版 `JAVA_HOME/bin/java` 时，需要自行显式设置同一兼容库和参数。

验收范围为默认 mixed mode 的版本查询、客体内 javac 编译 HelloWorld、jar 创建可执行 JAR，
以及通过 `-jar` 加载新生成示例的 C1/C2 编译与执行。
其他 GC、AWT/Swing、JNI、网络框架、向量化和长期多线程负载需要分别扩展验收。
用户程序没有设置单实例或启动频率限制。

## 回归

```sh
python3 -m unittest discover -s tests -p test_linux_abi.py -v
python3 -m unittest discover -s tests -p test_jdk_runtime.py -v
python3 -m unittest discover -s tests -p test_jdk_qemu.py -v
python3 -m unittest discover -s tests -p test_thread_preparation.py -v
python3 -m unittest discover -s tests -p test_scheduler_sleep_wake.py -v
python3 tests/run_jdk_qemu.py --artifact-dir /tmp/xj380-jdk17-smoke --cpus 4 \
    --execution-mode mixed --jar-probe --jit-probe --gui-regression --timeout 900
```

客体测试通过生产登录、桌面和 busyterm 启动 Java，使用独立 ext4 镜像；不会覆盖共享
`XJ380.img` 或 `serial.log`。结束后读取客体产生的版本输出、HelloWorld 输出和退出状态，
并保留 `result.json`、串口日志、截图及镜像。`--cpus 1` 可用于单核复核。
`--execution-mode int` 可复核解释器配置；`--jit-probe` 仅接受 mixed mode。
`--javac-probe` 同时检查 javac 版本、UTF-8 文件名编码、编译退出码，以及客体生成的 class
的 SHA-256 和 Java 17 格式（major 61）。输出目录中已有文件或为符号链接时，测试会在启动前拒绝。
`--jar-probe` 自动启用客体编译，再通过 `jar17` 将该 class 写入启动前为空的 `jar-out`。
普通执行和强制 JIT 执行均改用 `-jar`；读回 JAR 后验证 CRC、主 manifest 入口、内嵌 class
与客体编译产物一致，并检查没有外部 `Class-Path`。JAR 的入口和内容不由主机打包工具生成。
未指定 `--timeout` 时，普通测试、javac 测试和 JAR 测试的上限分别为 180、600 和 900 秒。

`--jit-probe` 额外以 `-Xcomp -Xbatch` 同步编译并执行 `HelloWorld.main`，用
`-XX:+LogCompilation` 保存 XML。验收同时要求示例输出正确、退出码为零，以及带有实际入口
地址和代码大小的 `nmethod` 记录。仅排队、编译失败、其他方法或未闭合日志均不能作为通过依据。
这些选项仅用于测试，不会进入默认启动脚本。选项格式参见
[Java 17 命令文档](https://docs.oracle.com/en/java/javase/17/docs/specs/man/java.html)。

旧探针使用 `PrintCompilation`，会输出大量被排除的方法；单核 TCG 下曾因逐行磁盘日志超时。
当前探针使用 XML 记录并保留原始输出，减少日志 I/O，未改变编译或执行条件。

## 客体 JAR 阶段记录（2026-11-16）

在 `/tmp/xj380-jdk17-jar-clean`，以父仓库 `d00a2547` 和内核子模块 `90e0da9`
为基线完成隔离全量构建。本轮增加 `jar17` 入口和 JAR 验收流程，无新增内核或兼容库修改。
测试通过正常登录和 busyterm，依次在系统内编译源码、创建带 `Main-Class: HelloWorld`
的默认压缩 JAR，再以开启 JIT 的 `java17 -jar` 运行：

| 配置 | javac 与 jar | 普通 `-jar` 执行 | 从 JAR 加载的主方法 JIT 证据 | 桌面回归 |
| --- | --- | --- | --- | --- |
| 单核 | 17.0.21，编译、打包退出码均为 0 | mixed mode，输出正确，退出码 0 | C1 level 3、C2 level 4，退出码 0 | 未扩展 |
| 四核 | 17.0.21，编译、打包退出码均为 0 | mixed mode，输出正确，退出码 0 | C1 level 3、C2 level 4，退出码 0 | 第二个终端和控制中心正常 |

两轮的 `javac-out` 和 `jar-out` 均在启动前为空。读回 JAR 的 CRC 正常，manifest 主节的
入口为 `HelloWorld`，没有外部 `Class-Path`；内嵌 class 使用 DEFLATE 压缩，与各自客体
现场编译的 major 61 class 逐字节一致。普通与强制 JIT 执行均使用 `-jar`，输出均为
`HelloWorld on XJ380`。普通执行没有传入 `-Xint` 或强制编译参数。

全量构建（830/830）与 15 项 JDK 安装、适配和验收证据回归通过。
原始成功记录位于 `/tmp/xj380-jdk17-jar-{1,4}cpu`；汇总与保留的 JAR、class、编译 XML、
串口日志和截图位于 `out/jdk17/jar-acceptance.json` 与 `out/jdk17/jar-{1,4}cpu`。
交付镜像为 `out/XJ380-jdk17-jar.img`（962 MiB），读回校验为 `out/jdk17/jar-image.json`。
镜像的 GPT、启动绑定、JDK/终端运行时文件清单均通过校验；内核、兼容库及三个入口脚本
与两轮验收一致，镜像不包含测试专用账户。

本阶段验证可执行 JAR 的创建和运行，未扩展到签名、多版本 JAR、Maven/Gradle 或性能测量。

## 客体 javac 阶段记录（2026-11-16）

在 `/tmp/xj380-jdk17-javac-clean`，以父仓库 `8933b3a0` 和内核子模块 `90e0da9`
为基线完成隔离全量构建。本轮增加 javac 入口和 UTF-8 运行时数据，无新增内核修改。
测试通过正常登录和 busyterm，从保留中文快捷方式的桌面目录编译：

| 配置 | javac 版本与源码编译 | 新 class 的普通执行 | 新 class 的 JIT 证据 | 桌面回归 |
| --- | --- | --- | --- | --- |
| 单核 | 17.0.21，退出码 0 | mixed mode，输出正确，退出码 0 | C1 level 3、C2 level 4，退出码 0 | 未扩展 |
| 四核 | 17.0.21，退出码 0 | mixed mode，输出正确，退出码 0 | C1 level 3、C2 level 4，退出码 0 | 第二个终端和控制中心正常 |

两轮的 `/users/runtimeprobe/javac-out` 均在启动前为空；生成的 class 为 major 61，
SHA-256 为 `1414c30b540953b4d58fd006fa6f2067dc6441510a7c406b1c9a10ee2c32d27f`。
编译器报告的本地文件名编码为 `UTF-8`；普通执行和强制 JIT 执行均输出 `HelloWorld on XJ380`。
11 项 JDK 验收回归、22 项终端运行时回归及 Linux ABI 的 ASan/UBSan 回归通过。

原始成功记录位于 `/tmp/xj380-jdk17-javac-final-1cpu` 和
`/tmp/xj380-jdk17-javac-diagnostic-4cpu`。汇总、原始 class 和编译 XML 位于
`out/jdk17/javac-acceptance.json` 与 `out/jdk17/javac-{1,4}cpu`。
交付镜像为 `out/XJ380-jdk17-javac.img`（962 MiB），读回校验为 `out/jdk17/javac-image.json`。

首次测试因 locale 数据遗漏而编译失败；补齐后，早期 360 秒的 TCG 时间窗口曾超时。
最终使用 600 秒上限完成验收，并保留先前失败/超时记录。此结果验证编译与执行正确性，
未测试编译速度、大型工程、注解处理器或构建工具。

## JIT 阶段记录（2026-11-16）

在独立工作区 `/tmp/xj380-jdk17-jit-clean`，以父仓库 `24108e2e`、内核子模块 `b09b1d3`
加上本轮启动配置和测试修改完成全量构建。该构建不包含原工作区仍在开发中的 NTFS/WSOD 改动。
随后使用同一份新构建的内核和未修改的 Temurin JDK，通过正常登录、桌面和 busyterm 验收：

| 配置 | 版本查询 | 普通 HelloWorld | 强制编译后的 HelloWorld | 桌面回归 |
| --- | --- | --- | --- | --- |
| 单核 | mixed mode，退出码 0 | 正常，退出码 0 | C1 level 3、C2 level 4，退出码 0 | 未扩展 |
| 四核 | mixed mode，退出码 0 | 正常，退出码 0 | C1 level 3、C2 level 4，退出码 0 | 第二个终端和控制中心正常 |

XML 记录的 C1 方法代码为 1032 字节，C2 为 512 字节，均带有非零机器码入口。
编译后的程序输出同样为 `HelloWorld on XJ380`。普通命令未传入 `-Xint`、`-Xcomp` 或
`-Xmixed`，保留 JVM 默认编译策略；强制编译选项只用于单独的证据采集。

原始记录位于 `/tmp/xj380-jdk17-jit-clean-1cpu` 和 `/tmp/xj380-jdk17-jit-clean-4cpu`。
可交付镜像为 `out/XJ380-jdk17-jit.img`（834 MiB），由相同的隔离构建生成；
验收汇总位于 `out/jdk17/jit-acceptance.json`，镜像读回与哈希记录位于 `out/jdk17/jit-image.json`。
8 项 JDK 安装/适配/编译证据测试及 Linux ABI 的 ASan/UBSan 回归通过。
该结果未测量 JIT 加速比，也不代表已覆盖复杂应用、其他 GC 或完整 Linux 兼容性。

## 解释器阶段记录（2026-11-16）

QEMU TCG、2 GiB 内存、ext4 系统分区，经过正常密码登录和 busyterm，以显式 `-Xint`
配置启动原版 JVM：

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
