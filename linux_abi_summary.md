# Linux ABI 检测总结

- 内核：`7.3.6-3-cachyos`
- 架构：`x86_64`，64 位用户态
- syscall 通过率：**317/385 (82.3%)**
- 通过：317；失败：2；策略阻止：6；内核/文件系统不可用：11；未测试：49

## Namespace

| 类型 | 当前 namespace | 创建探测 | errno |
|---|---|---|---:|
| cgroup | `cgroup:[4026531835]` | allowed | 0 |
| ipc | `ipc:[4026531839]` | allowed | 0 |
| mnt | `mnt:[4026531832]` | allowed | 0 |
| net | `net:[4026531833]` | allowed | 0 |
| pid | `pid:[4026531836]` | allowed | 0 |
| time | `time:[4026531834]` | allowed | 0 |
| user | `user:[4026531837]` | allowed | 0 |
| uts | `uts:[4026531838]` | allowed | 0 |

## Cgroup

- 文件系统：`cgroup2`
- 控制器：`cpuset cpu io memory hugetlb pids rdma misc dmem`
- 当前进程成员路径：`0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-com.microsoft.VSCode-2772.scope`
- `/tmp` 文件 syscall 测试：通过

## 口径

通过率分母是已安装架构 syscall 头文件枚举出的唯一编号总数。只有使用 syscall 专用参数且返回值/结果校验通过的项目计入通过；策略拒绝与未测试项目仍计入分母。syscall 清单可能与当前运行内核的完整 syscall 表不同。
