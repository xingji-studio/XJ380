# 设备查看器与枚举 API

在启动器搜索「设备查看器」或 `devices`，也可以运行 `/apps/system/devices/devices.elf`。
左侧按类别列出设备，右侧显示当前项的属性。单击分类或按回车可展开和收起，方向键和翻页键可切换选择。
直接输入名称、硬件 ID 或 PCI 地址即可筛选，Esc 清空搜索，F5 刷新列表。

例如，搜索 `8086:10d3` 可查看 E1000E 控制器及其已经注册的网络接口。
有多张同型号网卡时，可用 `0000:03:00.0` 这样的地址匹配接口和控制器。
只出现 PCI 记录时，可以用该地址查找串口日志中的驱动初始化结果和后续 DHCP 日志。

## 数据范围

- PCI 列表包含启动时枚举的所有 PCI 功能，包括桥、多功能设备和没有匹配驱动的设备。
  固件提供 MCFG 时按段和总线范围扫描，配置空间基址相对于总线 0。
  参见 [ACPI 中的 PCI 主桥与 ECAM](https://docs.kernel.org/PCI/acpi-info.html)。
- 运行时列表包含系统注册的磁盘、分区、光驱、字符设备、帧缓冲区、网络接口和 xHCI 枚举的 USB 设备。
  USB 信息取设备描述符。若设备级类别为 0，使用第一个接口的类别、子类和协议。
- 两个列表分别统计总线功能与系统设备。同一物理网卡可同时有 PCI 记录和网络接口，磁盘也可以有多个分区。
  刷新会重读系统注册表和启动时的 PCI 快照。当前不触发 PCI 总线热扫描，不提供启停、卸载或配置空间写入操作。

## 调用约定

包含 `<xdevices.h>` 或 `<xapi.h>`。两个函数的容量均以记录条数计，缓冲区由调用者管理。

```cpp
int64_t xapi_ListPCI(XapiPciDevice *devices, uint64_t capacity);
int64_t xapi_ListDevices(XapiDeviceInfo *devices, uint64_t capacity);
```

传入 `nullptr, 0` 查询总数。容量大于 0 时返回实际复制的记录数，最多为 `capacity`。
容量不足时只复制能容纳的前几条。返回负数表示失败，包括空指针 `-EINVAL`、无法写入用户缓冲区
`-EFAULT` 和内存不足 `-ENOMEM`。USB 热插拔可改变两次调用之间的数量，应用可多分配一条记录，
若缓冲区被填满则重新查询。完整示例见 [设备查看器](../user/devices.cpp) 中的 `snapshot`。

```cpp
XapiPciDevice devices[32] = {};
int64_t n = xapi_ListPCI(devices, 32);
for (int64_t i = 0; i < n; ++i)
{
    const auto &p = devices[i];
    printf("%04x:%02x:%02x.%u %04x:%04x %s\n", p.segment, p.bus, p.slot, p.function,
           p.vendor_id, p.device_id, p.name);
}
```

`XapiPciDevice` 占 80 字节。地址由段、总线、槽号和功能号组成。`class_code` 的低 24 位依次为类别、
子类、编程接口，每项 8 位。`header_type` 只包含配置头类型。`name` 为类别描述，驱动绑定状态需另行确认。

`XapiDeviceInfo` 占 96 字节。按 `kind` 解释字段。块设备提供容量和逻辑扇区大小。
USB 设备提供端口路径、VID/PID 和主控制器地址。网络接口提供名称、接口编号以及可用的 PCI 标识。
编号仅在对应子系统中有意义。两种结构都只包含值和以零结尾的名称。

## VMware 网卡

| VMware 型号 | PCI ID | 驱动 | 收发方式 |
| --- | --- | --- | --- |
| E1000 | `8086:100e`、`8086:100f` | `e1000.sys` | 保留原有支持 |
| E1000E | `8086:10d3` | `e1000.sys` | 82574L，队列 0，传统描述符 |
| VMXNET3 | `15ad:07b0` | `vmxnet3.sys` | UPT 1，单队列轮询，见 [VMXNET3 设备接口定义](https://raw.githubusercontent.com/DPDK/dpdk/main/drivers/net/vmxnet3/base/vmxnet3_defs.h) |
| PCnet / vlance | `1022:2000` | `pcnet.sys` | 32 位 DMA，软件模式 2，见 [AMD Am79C970A 数据手册](https://ipv4.pccomponents.com/datasheets/ADVAN-AM79C970AVC.pdf#page=63) |

当前按 MTU 1500 运行。多张网卡可同时注册，默认网络接口由现有网络栈选择。

## 回归验证

使用包含本次内核、模块和应用的 ext4 镜像执行 `python3 tests/run_devices_qemu.py --image XJ380.img`。
测试依赖 QEMU、OVMF、debugfs 和当前构建输出。脚本只改动临时副本。
它依次启动三个单网卡配置，并在 Q35 和 i440FX 上分别启动三网卡配置，核对 PCI 日志、桥后设备、USB 及接口归属、分区记录、
短缓冲区和错误指针，并通过隔离的本机回显进程逐字节校验 512 KiB TCP 数据。
