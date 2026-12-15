# HMCL 地形遮挡测试

此选项只用于 XJ380 随附的 Minecraft 1.20.4、默认资源、Java 17 和 854×480 原生窗口。
构建入口和实测结果见[启动指南](../README.md)。HMCL 调用的游戏包装器会加载一个 Java agent。
它在内存中插入渲染钩子，客户端 JAR 和资源文件保持原样。它属于修改过的渲染路径，即使 F3 仍显示 vanilla。
不支持自定义核心着色器、其他渲染模组或其他客户端版本。

## 每帧处理

1. [Agent.java](Agent.java) 核对目标类的 SHA-256 和预期的指令匹配次数。三个目标分别为
   图集 `gem`、顶点缓冲 `eqe` 和世界渲染器 `ftf`。JDK 内部 ASM 仅通过游戏 JVM 上显式导出使用。
2. [Cull.java](Cull.java) 在上传时保存网格的包围盒。每个四边形的完整范围归入一个子区域，
   跨区域的顶点也必须计入。每个区段最多有 8×8×8 个子区域。透明物体的索引重排保留顶点范围，
   上传新顶点和释放缓冲会使旧记录失效。图集重新加载时丢弃已有快照。
3. 转向或移动时，[NearSections.java](NearSections.java) 只取当前可见列表中的近处遮挡面。
   [Cpu.java](Cpu.java) 合并同平面、同朝向的完整方块面，投影到与窗口同尺寸的位图。
   22 格是产生遮挡的深度上界。远处物体只有在完全被遮住时才能略过，游戏仍加载和检查视距内的区块。
   [Boundary.java](Boundary.java) 保护轮廓边缘，[Opacity.java](Opacity.java) 检查白名单纹理各级 mipmap、
   UV 和顶点透明度。关闭混合时，原版 solid 着色器写入所有未裁掉的片元。
4. 相机和矩阵连续 12 帧保持一致后，完整提交地形，采集一次深度。若遇到无法跟踪的网格，
   只使用它之前的深度。[Depth.java](Depth.java) 在 GPU 上取每个 4×4 区域的最远深度，
   仅读回 214×120 个浮点数，每次 102,720 字节。读回会等待 GPU，因此移动时避免反复触发。
   混合使透明度不可信时放弃深度遮挡。[Animated.java](Animated.java) 保护覆盖范围可能变化的动画纹理。
5. [Snapshot.java](Snapshot.java) 复核顺序、位置、编译状态和图层。复用时逐项检查
   网格、位移和渲染状态。只有整个包围盒或所有子区域都不可见才跳过绘制。
   半透明层仅使用前面地形层的遮挡结果。透明网格之间仍按原顺序绘制。
   不能确定时保留绘制。切换窗口尺寸后原版绘制仍可用，性能数据仅适用于测试尺寸。

## 本机回归

需要完整 JDK 17、已校验的本机客户端缓存、C 编译器、libEGL 和 Mesa llvmpipe。
在仓库根目录设置 `JAVA_HOME` 后执行以下命令。脚本使用临时目录，测试期间无需启动 QEMU。

```bash
bash integration/hmcl/terrain/test.sh
python3 -B -m unittest discover -s tests -p 'test_hmcl_image.py'
python3 -B -m unittest discover -s integration/mesa-minecraft-virgl/diagnostics -p 'test_*frame*.py'
```

测试装载本地原版类、顶点缓冲和着色器，比较启用和禁用剔除时的像素。
覆盖视角变化、方块更新、透明度为零的前景、索引重排、未知网格和快照失效。
这些小场景不能证明所有世界和资源组合的像素都相同。发现画面错误时，保留测试盘和存档，
在原先的标准 HMCL 盘中对比相同位置。两个磁盘后续存档各自独立。
