# 账户密码与认证

点击控制中心主页的“当前账户”卡片，或进入 **控制台 → 账户**。顶部提供 XINGJI 在线账户登录。
下方显示本地登录账户的用户名、
账户类型及七项账户权限，不把应用进程自己的 Visitor/临时权限当作账户权限。
点击“修改密码”，先输入当前密码，验证通过后再输入新密码及确认密码。
保存成功后当前会话继续使用，下次登录必须使用新密码。

## XINGJI 在线账户

XJ380 通过 `https://uc.xingjisoft.com` 的 OAuth 设备授权流程登录。用户只在 UserCenter
网页输入账号、密码并完成验证。用手机扫描配对页的二维码，或在浏览器中打开显示的网址，
输入授权码并核对权限后确认登录。二维码只包含固定地址 `https://uc.xingjisoft.com/oauth/device`，
不包含授权码、设备兑换码或令牌。扫码本身不会批准登录。
本地开机登录、权限和密码库独立运行，离线时仍可使用本地账户。

### 服务端登记

在 UserCenter 的“管理中心 → OAuth 客户端”中新建“软件应用（设备授权）”，启用持久登录、
基本资料、注册设备和 XJ380 系统更新。部署时设置 `UC_OAUTH_ENABLED=true` 和 `UC_PUBLIC_URL=https://uc.xingjisoft.com`。
首次启用也可通过 `UC_OAUTH_CLIENTS_FILE` 数组导入以下公开客户端，之后以后台配置为准。
已有的 `xj380` 客户端只要允许下列权限，显示头像无需重新登记或修改授权范围。

```json
{
    "client_id": "xj380",
    "name": "XINGJI XJ380",
    "device_authorization": true,
    "persistent_login": true,
    "allowed_scopes": ["profile", "devices:register", "xj380:updates"]
}
```

控制中心只接受同一服务的 `/oauth/device` 验证地址。XHTTP 校验证书且不跟随重定向。
`POST /api/v1/oauth/device_authorization` 申请短码，按返回间隔轮询
`POST /api/v1/oauth/token`。授权后用 `GET /api/v1/oauth/userinfo` 读取用户名和稳定 ID，
再向 `POST /api/v1/devices` 提交安装 UUID、名称 `XJ380 Computer` 和平台 `XJ380`。
首次登记和重复登记分别接受 201 和 200。安装标识见 [配置目录](CONFIG.md#xingji-账户的安装标识)。

### 账户头像

控制中心从 `profile` 授权的 `userinfo` 响应读取 `avatar_url`。只接受本站的
`/api/v1/avatars/<uuid>`，请求公开 PNG 时不携带访问令牌，也不跟随重定向。设备登记优先完成。
控制中心在后台解码最大 512 × 512 的 PNG，等比居中裁剪成 56 × 56 的圆形头像。
未设置头像、旧服务端缺少该字段或下载失败时显示默认账户图标，登录和设备登记不受影响。

头像缓存和 `session.dat` 位于同一受保护目录，单独保存为 `avatar.dat`。缓存只包含缩略图、
账户标识、图片相对地址和校验信息。内核依据当前会话、账户标识和修订号校验读写请求。
重启后首页可直接显示缓存。网站更换头像后，进入“账户”页点击“刷新”即可更新。
退出登录或切换在线账户时会将 `avatar.dat` 的内容全部置零并保留文件大小。
缓存损坏不会导致登录凭据失效。

### 会话与故障恢复

控制中心通过私有系统调用 `SXAH_ONLINE_ACCOUNT`（`128956723895689218`）访问会话。
该调用使用独立的 SXAH 编号，公开 XAPI 不提供对应入口。内核仅允许安装在
`/apps/system/ctrlmenu/ctrlmenu.elf` 的控制中心调用，并检查当前登录身份，按本地用户名推导目录。
刷新令牌、资料和设备登记回执保存在
`/users/<username>/credentails/xingji-account/session.dat` 的同一份快照内。
`credentails` 是磁盘目录名。访问令牌和一次性兑换码只在内存中使用。
常规文件接口不能直接读写、链接或移出凭据，即使应用拥有 NV 权限。
安装目录受写入保护。该机制依赖可信内核、控制中心和系统信任根，磁盘上的令牌没有加密，
无法防止离线读取介质。请保管好系统盘和备份。

打开账户页时先显示缓存。需要续签时先检查服务连通性。网络不可用时保留原凭据。
发起轮换前在内核锁保护下比较快照修订号，清除旧令牌并同步读回，成功后才发送刷新请求。
保存新令牌时再次检查修订号。网络结果不明确或写入中断时可能需要重新登录。
校验失败的记录不自动回退，选择“退出登录”可清空损坏的快照。
“退出登录”清除本地会话，不解除远程设备登记。可在用户中心的“软件授权与设备”中管理这两项。

### 验证

```sh
PYTHONPATH=tests python3 -m unittest test_xingji_account test_ctrlmenu_refresh test_auth test_permissions
VDISK_FS=fat32 VDISK_IMAGE=/tmp/xj380-account.img ./ninja -f build.ninja all vdisk
python3 tests/run_xingji_account_qemu.py --image /tmp/xj380-account.img --artifact-dir /tmp/xj380-account-test
```

QEMU 测试只在临时副本中替换 API 地址和 CA，保留公开认证页网址。测试使用本地 HTTPS 模拟服务，
覆盖主页跳转、短码确认、登记、圆形裁剪、重启复用头像、续签和退出清理。主机安装 Python 包
`zxing-cpp` 后，测试还会从配对页截图解码二维码，校验内容与公开认证页网址完全一致。
正式客户端登记后仍需用真实网页核对授权与设备列表。

## 存储与已有账户

账户库继续使用 `/system/config/usereg.dat`，不自动迁移到 `/config`。
v2 使用独立、固定宽度的磁盘记录，不再直接序列化运行时 `UserInfo`。
记录包含用户名、账户类型、权限掩码、凭据修订号、PBKDF2 参数、32 字节随机盐和
32 字节密码哈希；没有明文密码、可解密密码、环境变量指针或进程指针。
当前参数为 PBKDF2-HMAC-SHA256，600000 次，盐在创建和改密时重新生成。
保留的运行时 `UserInfo.password` 字段仅用于维持既有 ABI，发布会话时始终清零。

第一次读取旧账户库时，内核识别原来的 x86_64 `UserRegisterList` 格式，校验长度、
数量、字段终止符与权限表示，转换所有可登录账户。用户名、账户角色、自定义权限和
原有用户目录保持不变；内置 Root/System 账户不成为图形登录账户。
旧账户的空密码仍可验证；新建账户和修改密码不接受空密码。
原来的 63 字节密码完整保留；新接口最多接受 127 字节，超长输入返回错误，不截断后认证。
当前登录及改密界面保持原有 ASCII 输入方式。

迁移失败时不改成首次注册界面，也不覆盖已有账户重新创建管理员。
新版本账户列表和当前账户接口不返回盐、哈希或密码。

## 写入和恢复

认证服务管理三个私有文件：

| 路径 | 用途 |
| --- | --- |
| `usereg.dat` | 当前账户快照 |
| `usereg.dat.pending` | 新快照及当前版本的恢复副本 |
| `usereg.dat.commit` | 已提交快照的版本和校验值 |

三个路径均位于 `/system/config`。写入先暂存完整的新快照，关闭、同步并读回校验，
再更新提交记录，最后更新主快照。ext4 使用 `ext4fs_sync`；FAT 沿用逐次写入的
`f_sync` 和关闭错误检查。校验值用于检测不完整写入和损坏，不是抵御离线篡改的签名。

恢复只接受提交记录指向的确切版本及校验值。主文件损坏时可用同一已提交版本的
pending 文件修复；两个副本不可用、提交记录损坏，或 v2 丢失提交记录时拒绝认证。
不能自动回退到改密前的旧密码，也不能因读取错误重新开放首次注册。

提交记录已经写入、主快照写入或最终校验失败时，接口可能返回 `-EIO`，而新密码
已经提交。界面会提示保存结果未确认；排除磁盘故障后应先尝试新密码验证。
这与底层文件系统最终提交失败的语义一致，不能把所有 I/O 错误理解为回滚成功。

旧明文主文件在替换前覆盖其逻辑内容；不另外保存明文备份。不能保证清除磁盘历史扇区、
SSD 重映射区、文件系统日志或用户自行制作的旧备份，已有副本应按其存储介质另行处理。
恢复时三个文件应作为同一套数据维护，不能单独恢复旧 `usereg.dat`。

## 用户态加密及内核接口

用户态认证实现在 `user/xapi/network/xauth.cpp`，随已有 `libxnet.a` 按需链接。
登录、首次注册、当前密码验证及新密码提交共用同一组件。密码在应用内使用
RSA-3072 OAEP、SHA-256/MGF1-SHA256 加密后才进入系统调用；没有固定哈希代替密码传输。
OAEP label 为 `XJ380 auth v1`。

内核每次启动按需生成临时 RSA 密钥；私钥不写盘。挑战含一次性随机 nonce，绑定
调用进程、当前登录会话、账户名、操作类型及 60 秒有效期。挑战在解密前被消费，
包括无效密文在内都不能重复提交。进程退出时清除关联挑战及改密授权。
已登录时不能使用认证接口切换为另一用户名，旧会话中的进程也不能修改新会话账户。

| 系统调用 | 编号 | 数据 |
| --- | --- | --- |
| `XAPI_AUTH_BEGIN` | 7506 | `XAuthBegin` → `XAuthChallenge` |
| `XAPI_AUTH_FINISH` | 7507 | `XAuthRequest` → `XAuthResult` |
| `XAPI_ACCOUNT_INFO` | 7508 | `XAccountInfo` |

协议结构在同步的 `xauth.h` 中定义。旧明文系统调用 7454/7455 返回 `-ENOSYS`；
重新链接的 `xapi_UserLogin`、`xapi_UserCreateFirst` 保留原 C API 签名，但使用新加密协议。
需要重新构建登录程序及调用这些接口的旧程序，不能只替换内核后继续使用旧二进制。

升级已有安装时同步部署以下文件，并保留原账户库、用户目录及设置。新建的发行镜像
不包含旧安装的数据，不能把重建镜像当作账户迁移。

| 构建产物 | 安装位置 |
| --- | --- |
| `out/kernel.krl` | `/system/kernel.krl` |
| `out/graphics.sys` | `/system/mod/graphics.sys` |
| `out/login.elf` | `/apps/system/login/login.elf` |
| `out/ctrlmenu.elf` | `/apps/system/ctrlmenu/ctrlmenu.elf` |
| `resources/ctrlmenu.settings` | `/system/resources/ctrlmenu.settings` |
| `docs/CONFIG.md` | `/config/README.md` |

`xapi_UserVerifyPassword` 成功后返回一次性改密授权，绑定账户、会话、进程和凭据修订号。
`xapi_UserChangePassword` 在内核再次检查授权后才能写入新哈希，不能由应用指定其他账户。
授权在新密码挑战创建时消费；取消、超时、失败或并发改密后应重新验证当前密码。
界面要求二次输入确认，不把密码交给普通设置输入框、剪贴板或配置编辑器。
改密弹窗显式启用 IME 密码上下文，绕过拼音组合、联想与学习；关闭时恢复普通上下文。
登录窗口沿用图形层对 `XWIN_LOGIN` 禁用输入法组合的规则。
验证与保存期间显示进度提示、暂时隐藏操作按钮，并忽略计算期间排队的输入，
避免重复回车或提前键入的内容误触后续步骤。

认证服务用可恢复的阻塞互斥锁串行化，慢哈希、RSA 和 VFS 操作在可调度路径执行。
自旋锁只用于既有会话快照的短时间复制。所有盐、nonce 和密钥依赖内核统一安全随机接口，
内核优先使用 RDSEED、virtio-rng 和 RDRAND，启动时也会混入 UEFI RNG 或 TPM 2.0 种子。
仍未就绪时，首次阻塞请求会尝试通过健康检测的 CPU 抖动熵源，再由独立 ChaCha20 生成器输出。
键鼠与设备中断时序只作为附加输入。所有来源均不可用时，登录窗口清空密码并提示重试。
缺少可靠种子时返回 ENODATA，不回退到时间或地址生成的伪随机。详见 [随机源说明](RANDOMNESS.md)。
密码缓冲、派生临时值及改密授权使用不会被编译器省略的清零。
如果认证线程被强制终止，恢复服务会作废全部挑战并重新生成临时密钥；
为了不遍历可能处于更新中途的密码库对象，该次被中断的内核分配可能无法回收。

上述保护以应用、系统调用入口和内核可信为前提；它不替代进程隔离，也不防御已经控制
输入程序或内核的攻击者。普通文件权限不能直接读写账户库、导出其链接或移动父目录。

## 密码库与验证

使用项目已有 Mbed TLS 3.6.5，明确选择其 Apache-2.0 许可选项；没有修改 vendored 源码。
内核只编译 ASN.1、bignum、constant_time、HMAC-DRBG、MD、OID、PKCS5、platform、
platform_util、RSA 和 SHA-256 的显式允许列表，配置在
`OpenXJ380/include/user/auth_mbedtls_config.h`。两个 Ninja 生成器保持同一列表。

主机回归：

```sh
python3 -m unittest discover -s tests -p test_auth.py
python3 -m unittest discover -s tests -p test_permissions.py
python3 -m unittest discover -s tests -p test_login_lifecycle.py
```

认证测试执行实际生产代码及 Mbed TLS，使用内存 VFS 注入损坏和写入失败，并与 Python
`hashlib.pbkdf2_hmac` 比较哈希结果。覆盖已有账户、空密码兼容、权限保留、密文篡改、
nonce、跨进程、重放、超时、改密授权、恢复与硬件熵失败。弹窗测试覆盖先验证、二次确认、
掩码绘制、取消和超时清零。构建通过不能替代实际 QEMU 登录、改密和重启验证。
