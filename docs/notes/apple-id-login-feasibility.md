# wuji Apple ID / Anisette 登录可行性

2026-12-17。范围只限账号登录和 Anisette，不研究 App Store 应用解密，也不使用
`unfairplay`、真实设备身份或个人 Apple 凭据。代码基线是 wuji `main` @ `4393f64`、
ios-hyper `f43bf47`，并只读核对过 24A446 的已挂载系统卷。

同日更新：F1 与 F2/F3 的代码和构建已完成（文末），但还没有设备启动结果；登录本身未验证。
主机侧 App Store 下载、unfairplay 解密和 AppSync 安装的单独链路见
[appstore-host-install.md](appstore-host-install.md)；它不依赖本文的 Apple ID 登录进展。

## 结论

**现在不能把某个开关打开就得到 Apple ID 登录。** 它是可做的研究项，但还没有一条在
wuji 上走通的路径。最值得先试的是把 sheng macOS 上已经成功的三件事移到 wuji 的
iPadOS：逐进程 `vmm-hide`、预链接 `com.apple.driver.FairPlayIOKit`（让官方
SoftwareAES 的 0x899 真正被使用）、再逐个打开被 `lite=1` 关掉的 daemon。这个组合
**不涉及 App Store 应用解密**；它只是让 Apple 自己的账号栈认为这是一台正常的设备。

在它之前有两个现实问题：

1. sheng 在 iPadOS 上把 `adid` 和 `fairplayd.A2` 一起打开时，SpringBoard 没能
   启动完成（sheng `porting.toml` 的 usb 区 limits）。wuji 可能重现，也可能不同。
2. 即使 akd 拿到了 Anisette，没有锁屏密码的 keybag 仍可能让登录在保存
   GrandSlam token 时失败。ios-hyper 正是为一枚 passcode-only keychain token 写了
   `inject_kc.c`。这类修复要进入 `akd` / `accountsd`，而 wuji 目前没有给任意系统
   daemon 注入代码的通道。

另外，**账号登录成功也仍然不能运行 FairPlay 加密的 App Store 应用**。那是应用解密，
不在本文范围。不要把“设置里能登录”和“App Store 应用能运行”当成同一项完成度。

## ios-hyper 实际提供的是什么

README 宣称 App Store 可以下载安装，但使用指南同时写明：设备上的 Apple ID 登录尚未
走通，开发者手机上那个账号是怎么来的还没有整理成可复现流程
（`Documentation/ios-hyper-guide.md:198`）。源码里有大量账号和商店钩子，不能把 README
当作“任意用户可复现”的证据。

和账号有关的部分至少有四层：

1. **账号数据库和 Keychain。** `components/apple-id/src/inject_kc.c` 在 `akd`、
   `accountsd` 中把 `kSecAttrAccessibleWhenPasscodeSetThisDeviceOnly` 改成
   `kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly`。原因是没有真实 passcode/SEP 的
   passcode keybag 无法保存 `com.apple.gs.icloud.storage.buy`；akd 把保存失败当成
   致命错误，导致刚完成的登录被全局注销。它需要在 akd/accountsd 内运行。
2. **Storefront / Mescal。** `inject_mescal.m` 把 `-[AMSMescalSession signData:bag:error:]`
   交给本机 `sapd` 127.0.0.1:8099；`sapd` 使用 ipatool 的 SAP 引擎（Unicorn 跑
   CoreFP）。这解决的是 App Store 商店 API 的签名，不是 FairPlay 应用代码解密。
   它依赖只能留本地的 Apple 私有资源和构建缓存（`external/sapd/README.md`）。
3. **AMS / accountsd 的大量 shim。** `inject_store.c` 现在约 424 KB，被注入到
   appstored、amsaccountsd、AppStore、accountsd、jetpackassetd、itunesstored、
   storekitd 等进程；它还要在 accountsd 里建出 iTunes Store 账号类型
   （`HAKIOS_MAKE_TYPES=1`）。这不是一个可以整体搬进 wuji 的轻量补丁。
4. **预置的已登录状态。** `darwin/userland/root26-darwin.sh:510` 的 `APPLEID_STATE`
   把一份抓到的已登录账号状态烘进镜像。它不是新的登录流程，也不能从别人的设备
   复用它。

所以 ios-hyper 能借的是**故障点和顺序**（keychain class、Anisette、adid/fairplayd
的关系），不是把它的几百 KB 注入层或一份账号状态直接搬过来。

## wuji 当前状态和缺口

| 项 | wuji 当前证据 | 对 Apple ID 的含义 |
| --- | --- | --- |
| 激活 | 官方 24A446 ADT 的开发熔丝 Hactivation 路径已启动；无需 activation record | 不是缺口。无需 ios-hyper 的 `inject_mad.c` |
| Wi-Fi / 网络 | Settings 能加入网络；当前账户文档和 HANDOFF 已比 `gap-account.md` 旧结论更完整。每次重启仍需手工加入，系统可能存不住密码 | 登录前先人工连网；DNS、TLS 和网络时间尚未作为一个整体验证过 |
| 时间 | 没有确认的 RTC 服务或网络时间闭环；旧笔记里系统日期停在构建时间附近 | **先过关。** GrandSlam/TLS 需要正确墙钟；sheng iPadOS 也是靠联网时间而不是 RTC |
| daemon | `lite=1` 的 `lite_jobs` 明确包含 `com.apple.adid`、`com.apple.fairplayd.A2`、`com.apple.identityservicesd`、`com.apple.amsengagementd`（`package/BootWatchdogPolicy.c:31`）。`akd`、`accountsd`、`appleaccountd`、`appstored`、`itunesstored`、`storekitd`、`amsaccountsd` 不在这个列表里 | 不只是“打开一个开关”：要按日志逐步放行，而且可能触发 sheng 的 SpringBoard 问题 |
| VMM 隐藏 | F1 已把 0059 扩成官方的逐进程 `vmm-hide=<list>`，`wuji-vmm-hide=1` 的旧行为保留；`wuji-f 0x10000000` 在无显式参数时启用内置 Apple ID 列表 | 代码和构建完成；尚未在 TB324ZC 启动验证。默认 `wuji-f` 不含该位 |
| SoftwareAES | 组件已选入，0x899 / 0x8a4 的软件派生在 UniXNU `drivers/SoftwareAES/NativeAES.cpp` 中；wuji 尚未用 0x899 | 有底子，但没有在 wuji 上证明 FairPlayIOKit 会走到它 |
| FairPlayIOKit | F1 已把 24A446 kernelcache 里的 `com.apple.driver.FairPlayIOKit` 加入 prelink roots；构建的 closure 含它，现有回归策略仍通过 | 这是与账号 Anisette 有关的缺口，现已补上 prelink；尚未启动验证。这不是解密 App |
| Keychain | `aks=1 aks-sls=3`；软件 keybag；没有本地 passcode | 普通 after-first-unlock 项可用，passcode-only 项会失败。若要修，需要进入 `akd` / `accountsd` |
| 系统 daemon 注入 | AppSync 已有四份 owner-signed 副本和 owner trustcache（installd、backboardd、MobileInstallationHelperService、SpringBoard）；没有任意系统 daemon 的通用注入层 | 可以仿照 AppSync 的 owner-signed 副本 + LC_LOAD_DYLIB + trust hash 扩展，但这是新基础设施，不是现成通道 |
| 启动参数/位 | kernel 命令行 991/1000 字节；F1 回收原先未使用的 0x10000000（麦克风预留）为 `WUJI_F_APPLE_ID`；默认 `wuji-f=0x5aa01ae` 不变 | F1 不新增命令行参数。测试镜像用 `wuji-f=0x15aa01ae`；F2/F3 仍要再给 daemon 放行安排位 |

## 建议顺序

按失败点走，不要先移植 `inject_store.c`。

### A. 先证明网络和时间（不改代码，1 次启动）

- 标准镜像启动，人工连 Wi-Fi，确认 DNS 解析、HTTPS 和系统日期已经正确。
- 在登录前记一份 `kern.unixnu_fairplay_diag` 和 `akd` / `accounts` 的日志基线，
  确认现在是哪一步先失败。只做只读观察，不在这一轮输入凭据。
- 关卡：日期错误或 HTTPS 不通过就停在这里，后面的账号失败没有判别意义。

### B. 先做 sheng macOS 已验证的三件套（小改动，但需要新的启动字）

- 移植官方 `macos-vmm-present-proc-filter.patch`，与 0059 合并，让
  `backboardd` 成为进程列表中的一项，另设
  `vmm-hide=adid,fairplayd,fairplaydeviceidentityd,akd`。
- 在 wuji 的 24A446 prelink roots 加入 `com.apple.driver.FairPlayIOKit`，复核
  24A446 的 interior addend，并更新 wuji 的 prelink regression policy。
- 解决命令行预算：回收一个调查位（0x200/0x1000/0x10000/0x8000 等先 grep 确认
  无读者）或增加第二个功能字。不要为此删掉触摸/USB 等已验证参数。
- 验收不是“设置里能点登录”，而是：`fairplay_0x899_uses > 0`、`fairplayd` 不再
  立即退出、akd 日志出现 Anisette 成功，且 SpringBoard 仍能到第一帧。

### C. 逐个放行 daemon

- 先只 `enable-jobs=com.apple.adid`，再只 `enable-jobs=com.apple.fairplayd.A2`，
  最后两者一起。`BootWatchdogPolicy.c` 已支持 `enable-jobs`，不需要新增 policy
  代码；试验镜像仍要先解决 B 的启动参数空间。
- 每次看 SpringBoard 是否到第一帧、哪些 daemon 重启循环、akd/Anisette 日志。
- 如果两者同时打开必然卡死 SpringBoard，就保留可回退的单独位，不要默认打开。
  `identityservicesd`、`amsengagementd` 更晚再说，初始登录不应假定它们必需。

### D. 只有在登录已经走到 Keychain 失败时才做 class 修复

- 先确认错误是 `-25293` / `errSecAuthFailed`，且失败项就是 passcode-only 的
  GrandSlam token；不要凭猜测写 hook。
- 需要把 `akd` / `accountsd` 的 owner-signed 副本放进现有的 AppSync/owner-trust
  方式，加载一个只为这两个进程改 keychain class 的小 dylib。可以复用
  `scripts/stage-appsync-runtime.py`、`trust-append-module.py` 和 kernel 的
  union-mount 机制，但要新增这两个路径和相应 CDHash。
- **这是最重的一步。** 现有的 AppSync trust 只管用户 `.app` 的 CDHash 登记；
  owner-signed 系统副本走的是 owner trust 列表。两者不能混为一谈。

### E. 暂缓

- 不先移植 `inject_mescal.m` / `sapd`：它属于 App Store 的 storefront 签名问题，
  不是“设置里 Apple ID 登录”的第一个门槛。
- 不先移植 `inject_store.c` 的 400 KB hook 层，也不复用 `APPLEID_STATE`。
- 不做 `unfairplay`、enrollment snapshot 或任何解密 App 代码的事情。

## 若成功后的边界

- 可能走到：设置里的 Apple ID 登录、akd Anisette、普通账号 token 保存。
- 仍会失败或不可用：iCloud Keychain（没有真实 passcode/SEP）、BAA / SEP 证明、
  iMessage/FaceTime 注册、Find My/激活锁；以及 App Store 加密应用的运行。
- 用户必须自己在设置里输入账号和 2FA；不要把密码写进命令、日志、脚本或构建参数。
  用非主账号先试，Apple 可能对非 Apple 硬件上的登录做风控。

## 下一步

如果继续，先做 B 中**最小的可检验部分**：移植逐进程 `vmm-hide` 并预链接
FairPlayIOKit，同时用一次不登录的启动读取 0x899 计数。它不依赖用户账号，且能
在 D 的注入基础设施之前排除最大的未知数。

## F1 实施进展（2026-12-17 晚）

- `package/WujiAppleId.h` 定义 `WUJI_F_APPLE_ID 0x10000000`；`0059` 现在解析官方
  `vmm-hide=<list>`，并在设置该位且没有 `vmm-hide=` 时使用内置列表
  `backboardd,adid,fairplayd,fairplaydeviceidentityd,akd`。`wuji-vmm-hide=1` 对
  `backboardd` 的旧路径仍保留。`lite=1` 和默认 daemon 列表没有改。
- `com.apple.driver.FairPlayIOKit` 已加入 24A446 prelink roots。`scripts/package.sh
  --check --no-deps --os 27` 的 156 个补丁全过；prelink closure 44 项并包含该 kext，
  `wuji-prelink-regression.json` 仍通过。没有新增缺失/桩引用，也没有改该策略文件。
- 构建产物：kernel `3e4e5e5e…`；普通镜像 `images/apple-id-f1/boot.img`
  `084db524…`；设置 F1 位的镜像 `images/apple-id-f1-on/boot.img` `aa28de24…`。
  后者用 `--kernel-arg wuji-f=0x15aa01ae`，只多这一位。
- 本步没有连接设备（`adb` / `fastboot` 都没有列出设备），所以 **F1 没有设备证据**。
  下一步是只做 RAM 启动：先看 `kern.unixnu_fairplay_diag` 的 `vmm_hide_hits`、SpringBoard
  第一帧和回归；不要在这一步同时放行任何账号 daemon。

## F2/F3 实施进展（2026-12-18）

- `package/BootWatchdogPolicy.c` 在解析到 `WUJI_F_APPLE_ID` 时，不再把
  `com.apple.adid` 和 `com.apple.fairplayd.A2` 写进 `disabled.plist`；其他 lite job
  保持放行前状态。这个改动已编入内核并生成新镜像
  `images/apple-id-login/boot.img`（同时复制为 `images/appstore-ready/boot.img`），
  `wuji-f=0x35aa01ae`（F1 + AppSync + 默认位），sha256
  `688485cf02c050966e90c5b66b58b1d8be1d453127a2c233de5d5930134e1291`，
  kernel sha256 `8e15c9e23d010203609b3778c5d2d95dc54e74575d03d221b6a2002f5d08090a`。
- 前一版不含 F2/F3 的 AppSync 镜像保留在 `images/appstore-ready-f1/boot.img`，
  sha256 `956bad28292e92d853422ba44eb730f12910a9d0db1b9fd89cbf2aad12d64e71`。
- 这一版还没有上机启动。期望验收是：SpringBoard 正常出第一帧，然后用户在设置里
  自己输入 Apple ID / 密码 / 2FA。
- 仍未解决的门槛：没有真实 passcode 时，`akd` 保存 passcode-only
  `com.apple.gs.icloud.storage.buy` 会得到 `-25293`。ios-hyper 用
  `inject_kc.c` 在 `akd` / `accountsd` 内改 keychain class；wuji 尚未注入这个修复。
  如果设备端登录在密码/2FA 后停在这里，下一步是把该 hook 注入这两个 daemon，
  而不是继续打开更多 lite daemon。
