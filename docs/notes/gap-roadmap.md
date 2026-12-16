# wuji 长期适配路线图（对抗式复核 + 排期）

日期 2026-12-16。只读：没有 adb 写入、没有刷写、没有提交。
复核对象：`gap-matrix.md`、`gap-account.md`、`gap-cellular.md`、`gap-identity.md`（均在 `<scratchpad>/`）。
官方仓库已重新 fetch，全部与远端一致，没有新提交：UniXNU 46e7331、UniXNU-sheng 639d6a0、UniXNU-pudding 6571dfc、UniXNU-aston b8832d7。wuji-align 在 116f4cb。

---

## 0. 结论先行

1. **"序列号兼容逻辑"不需要做，也不应该做。** 官方（UniXNU、sheng、aston、pudding、myron）没有任何 SerialNumber/MLB/region-info 代码，只有一个平台种子 `unique-chip-id`。wuji 在机制上已和官方一致。真正要做的只有一件事：**确认 wuji 的种子是这台平板自己的值，而不是文档示例里的 `0x1`**，换种子时要做一次 `data-reset=1`。
2. **账号登录（Apple ID）在 iPadOS 上官方也没做到。** 只有 sheng 的 macOS 27.3 登录成功，而且 BAA 和 iCloud 钥匙串仍然失败。sheng 的 iPadOS 同时打开 adid 和 fairplayd.A2 时 SpringBoard 起不来。wuji 可以去试，但这是研究项，排在 Wi-Fi 进设置之后。iCloud、推送、iMessage/FaceTime、App Store 购买的应用、查找、激活锁都不在范围内。
3. **移动网络（蜂窝）是最大的长期项目。** 硬件可行：SoC 内置 MPSS，控制面走 GLINK/QRTR/QMI。但没有任何 IPA v5 实现可以参考，而且 iPadOS 27 是否还保留高通（Mav）基带启动路径没有验证过。合理目标是分阶段推进：先在内核日志里看到注册和 IMEI，再做数据，最后才是设置里的蜂窝页面。
4. **官方已有而 wuji 还缺、回报最高的几项：** Wi-Fi 能在设置里加入、蓝牙接入系统、音频服务、AppSync 侧载、平台休眠、温控压力等级、视频硬解。这些都有 sheng 在同一个 iPadOS 27.0.1 24A446 上做设备验证过的代码。

---

## 1. 对抗式复核：需要更正或降级的说法

按严重程度排序。每一条都重新核对过出处。

| # | 原说法（出处） | 核对结果 | 更正 |
| --- | --- | --- | --- |
| C1 | gap-account §2、清单"lockdownd/Trust: wuji-f=0x42200af leaves bit 0x100 off → **Missing**" | **部分错误。** 50e31bf 已在设备上验证 Apple USB 设备栈（apfs-104）：Mac 识别为 `iPad 05ac:12ab`，速率 480 Mb/s；lockdownd 有应答；`idevicepair pair/validate` 成功；idevicesyslog 能收到日志。0x100 没开，是因为它和 0x1 USB 串口控制台用同一个控制器，0x1 打开时它拒绝启动（WujiUsb.cpp:9）。 | 状态应为"已实现并在设备上验证，默认关闭，与 0x1 互斥"。Trust 弹窗、installation_proxy、afc 在 wuji 上**没有记录**，仍需验证。gap-matrix 写的"DV（50e31bf, wuji-f 0x100）"是对的，只是漏了"默认关闭"。 |
| C2 | gap-matrix §1.3 Apple ID 行："wuji 已带 SoftwareAES 和 wuji-vmm-hide=1（package/BootWatchdogPolicy.c:71-77，**同样隐藏 adid、fairplayd、fairplaydeviceidentityd、akd**）" | **错误。** BootWatchdogPolicy.c:71-77 中的 `vmm-hide=adid,...` 写在 `#if XNU_TARGET_OS_OSX` 里面，而且 wuji 的 XNU 不读 `PE_builtin_boot_args`（porting.toml:47、298）。`wuji-vmm-hide=1` 是 patch 0059，只对 backboardd 隐藏 vmm-present。 | 以 gap-account 和 gap-identity 的写法为准：wuji 在 iPadOS 上**没有**面向 Apple ID 守护进程的 vmm-hide。 |
| C3 | gap-identity、清单："The seed value is **very likely 0x1**" | **证据不足。** 文档确实只给了示例值：HANDOFF.md:72（旧的 WSL 快速重打包）、README.md:26、PORTING_ROADMAP.md:40、package.yml:8,126。但现在的本地构建用的是 Mac 上的 `unixnu release`，scratchpad 和仓库里都没有找到设置种子的脚本；CI secret 读不到。 | 改为"**实际值未知**；文档只示范了 0x1"。行动项：由用户本地确认是否为 0x1，只回答是或否，不打印值。 |
| C4 | 清单"wuji-f bit … off by default"（gap-account 第 4、6 步，gap-cellular 第 2 步，多处都写"新建一个 wuji-f 位"） | **没考虑预算。** porting.toml:47 说 wuji-f 的"all 32 bits assigned"，命令行用了 1000 字节里的 991 字节（board.toml:100-105）。但 grep 结果显示 0x400000、0x800000、0x1000000、0x2000000 以及 0x8000000 以上各位，在 package/、patches/、scripts/ 里都没有读取者。 | 分配新位前先做一次**位审计**。可选做法：回收只读调查位（0x200、0x1000、0x10000），或者增加第二个参数字 `wuji-f2=`（约 14 字节）。 |
| C5 | 清单"RTC: confirm the PMK8850 RTC, as pudding does"；gap-account 把"正确的时钟"当作硬前提 | 方向对，但补充两点：(a) wuji.dts:10090 已有 `rtc@6100 qcom,pmk8350-rtc`；pudding 在 iOS 17 上读这个 RTC，用户确认墙钟正确（pudding porting.toml:217、346）。(b) sheng 的 iPadOS **没有** RTC 服务："日历从内核构建日期前一天开始，直到拿到网络时间"（sheng porting.toml:1284）；sheng 的 board-clock 只用于 macOS，而且"Not yet run on hardware"（porting.toml:947）。 | Wi-Fi 能上网后，网络时间就能满足 akd/TLS 对时钟的要求，所以 RTC **不是**账号登录的硬阻塞项，只是体验项。照 pudding 的做法读 RTC 即可，属于低风险。 |
| C6 | 清单"Haptics motor: inventory the hardware first; starlte and apollo use the AW8697" | 硬件已经能确定：wuji.dts:24493-24522 有 `awinic,haptic_hv_l`，I2C 地址 0x5a，status ok，属性名是 `aw8693x_*`；另有 PMIC 节点 `qcom,hv-haptics@f000`（11134）。 | 芯片属于 **AW8693x** 系列，不是 AW8697。starlte 和 apollo 只能参考框架，寄存器需要按 AW8693x 重新做。 |
| C7 | 清单"Stylus, and external display over DP-Alt: both unverified for TB324ZC" | 部分已知：触控 IC 同时报告笔设备（product 0x0210，wuji porting.toml:327）；wuji.dts:39989 有 `qcom,dp-display` status ok，12465 有 `altmode-glink`。 | 硬件存在已有 DT 证据，还没确认的是实际配件和线缆。笔数据走同一颗 GT9976N，工作量比原先估的小。 |
| C8 | 清单"Record upkeep: the wuji porting.toml input area still says planned" | 记录落后的不止这一处：bluetooth limits 还写"stays at 115200 baud"（390db98 已改成 3.2 Mbaud）；audio limits 还写"The ADSP has never been started … no sound has played"（e2c95fe 已经放出测试音）；porting.toml **没有 usb 区**，尽管 50e31bf 已和 Mac 配对。 | 记录维护应覆盖 input、bluetooth、audio、新建 usb 区，以及蜂窝区（gap-cellular §9 的草稿）。 |
| C9 | gap-matrix §1.1 sheng 蓝牙"重启后回连" | 属实（sheng porting.toml:683、757）。补充：配对密钥依赖 AKS，而 AKS 的包裹密钥来自种子。 | 种子要**在第一次蓝牙配对之前**定下来，否则换种子会丢掉配对。这一点决定了下面批次的顺序。 |
| C10 | gap-cellular 关于工作量和成功率（4-6 周 / 约 60% 等） | 这是作者估计，不是测量值，没有设备证据。pong 的源码仓库返回 404，无法独立核实，只有记录文本（pong.toml）。 | 保留原数字，但标为"估计"。路线图按检查点推进，不按周数承诺。 |
| C11 | gap-account 第 4 步"Port the official macos-vmm-present-proc-filter.patch into the iPadOS series" | 官方补丁只在 macOS profile 系列里，iPadOS 上从来没用过。 | 这是**超出官方**的改动，wuji 会是第一个做的。要按"官方做法优先，再看证据判断"的原则，标为实验项，并准备回报上游。 |
| C12 | gap-identity 第 1 步"convert to 8 hex digits, sheng's format" | erhai 接受 64 位的高通芯片序列号（erhai-xingxing19035.toml）；sheng 用 8 位十六进制；wuji 的 CI 接受 8 到 16 位。 | 两种写法都符合官方做法。`soc0/serial_number` 通常是 32 位十进制，换算后正好 8 位十六进制。 |

**核对后成立的说法（摘要）：**
- QcomBaseband 固定在 dd0199c，`os_abi` 只有 21H461，`verified_devices = []`（components.toml:555-572）。
- 基带占位序列号 `CBS_SERIAL 0x0c0ac42b`，注释为"no real serial number leaves this machine"（coachz_bb_sahara.h:39-40）。
- wuji.dts 中：`qcom,canoe-modem-pas`、`modem.mdt`/`modem_dtb.mdt`、glink-label `mpss`、`ipa-hw-ver 0x18`、`ipa_fws`、`pas-ids 0x0f`。
- FairPlayIOKit 只在 macOS 27.3 profile 的 prelink roots 里（profile.toml:55-60）。
- security.md:100 原文"FairPlay decryption and App Store account authorization are not provided"。
- network.md:116：系统存不下 Wi-Fi 密码。
- sheng porting.toml:779：iPadOS 上 fairplayd.A2 和 adid 保持关闭；porting.toml:1284：macOS 上 Apple ID 登录完成，BAA 返回 -26275，IDMS 返回 401。
- wuji 侧：`[payload.runtime] enabled = false`（board.toml:111-112）；lite=1 列表里有 CommCenter、adid、fairplayd.A2；fairplayd.A2 在 int-176 上 6 分钟内启动 22 次（BootWatchdogPolicy.c）。
- 种子相关文案确实写了示例值 0x1，package.yml:8 也确实写着"TB324ZC ECID"（这个说法不对，联想设备没有 ECID）。

---

## 2. 优先级打分

评分 1-5。价值指对用户日常使用的价值；工作量和风险都是越高越重；合规一栏标明是否触及身份规则。

| 项目 | 价值 | 工作量 | 风险 | 合规 | 官方参考 | 结论 |
| --- | --- | --- | --- | --- | --- | --- |
| Wi-Fi 在设置里加入 + MSI | 5 | 2 | 2 | 合规 | sheng DV | **P0**（修复中，"修好之后"的起点） |
| 蓝牙接入系统（qbt_geni、DT 节点、bluetoothd） | 5 | 3 | 2 | 合规（MAC 由种子派生） | sheng DV（AirPods） | **P0** |
| 音频服务连接（apfs-127 StartIO） | 5 | 2 | 2 | 合规 | sheng DV | **P0** |
| 种子确认 + 记录维护 + 位审计 | 3（前置条件） | 1 | 1 | 合规 | 官方做法 | **P0**（不用开机） |
| USB 0x100 设为常用模式 + AppSync | 4 | 1-2 | 1 | 合规 | sheng DV | **P1** |
| RTC 墙钟（只读） | 2 | 1 | 1 | 合规 | pudding DV | P1（顺带做） |
| 麦克风 / 录音 | 4 | 3 | 2 | 合规 | sheng DV | P1 |
| 平台休眠 / 唤醒 | 5 | 4 | 4（容易卡死） | 合规 | sheng（macOS 定时唤醒，iPadOS 部分） | P1（单独一批） |
| 温控压力等级 + GPU DCVS | 3 | 2-3 | 2 | 合规 | sheng 有源码，未上硬件 | P1 |
| 电池写操作（低电量关机） | 3 | 2 | 3（sheng 在 vnode_rele_ext 处 panic） | 合规 | sheng 部分 | P2 |
| 视频硬解（Iris） | 3 | 4 | 3 | 合规 | sheng 部分 DV（SM8550 VPU，代际不同） | P2 |
| QRTR 共享层 + 传感器 SEE | 4（自动旋转、自动亮度） | 4 | 3 | 合规 | sheng QcomQrtr；没有机型有真实传感器数据 | P2（同时是蜂窝的基础） |
| 触觉（AW8693x） | 2 | 2 | 1 | 合规 | starlte/apollo（不同芯片） | P2 |
| Apple ID 登录（iPadOS） | 4 | 3-4 | 4（SpringBoard 卡住；账号可能被风控） | 合规，但必须由用户本人登录 | 只有 sheng macOS | P2 研究项（前置：Wi-Fi、种子、USB） |
| 蜂窝：MPSS → QMI 注册 | 3 | 4 | 4 | 合规（用本机自己的 IMEI，EFS 只读） | Coachz、pong | P3 |
| 蜂窝：IPA v5 数据 | 4 | 5 | 5 | 合规 | 无任何实现 | P3 |
| 蜂窝：设置 > 蜂窝页面（QcomBaseband on 27） | 3 | 4 | 5（ABM Mav 路径未知） | 合规；真实激活/TSS 票据不在范围内 | Coachz（iOS 17） | P3（先做 go/no-go） |
| GNSS | 3 | 3 | 3 | 合规 | 没有机型做到定位 | P3（依赖 QRTR LOC 服务） |
| USB 主机模式 | 2 | 2 | 2 | 合规 | sheng 部分 | P3 |
| 手写笔 | 2 | 2-3 | 2 | 合规 | 无 | P3 |
| DP-Alt 外接显示 | 2 | 4 | 3 | 合规 | 无 | P4 |
| 相机 | 3 | 5 | 4 | 合规 | starlte（三星，非 SM8850） | P4 |
| AirDrop/AWDL | 2 | 4 | 3 | 合规 | 只有 sheng macOS 源码 | P4 |
| iCloud、推送、iMessage/FaceTime、App Store 购买应用、查找、激活锁、BAA、Face ID | — | — | — | **不在范围内** | 官方都没做 | 不做 |

---

## 3. 测试批次（按开机次数组织）

原则：遵守"新功能尽量一起测"；共用未加锁硬件的功能分开；最近卡死过的功能单独测（apfs-103 在 0x8 加 0x20 时卡死）；LIMIT 要大于 wuji-autoreset 加约 180 s。

### 批次 0：不用开机（几小时）

0.1 **种子。** 由用户确认当前种子是不是 0x1（只答是或否）。如果是，就从 Android 只读取一次 `/sys/devices/soc0/serial_number`，换算成 8 位十六进制，只写进 GitHub secret 和本地未跟踪的配置文件。CI、本地构建和快速重打包要用同一个值。种子不进 git、不进日志、不进 porting.toml。

0.2 **文案修正**（提交前需要用户同意）：
- package.yml:8 删掉"TB324ZC ECID"的说法；
- README:26、PORTING_ROADMAP:40、HANDOFF:72 改成"本机高通芯片序列号"。

0.3 **wuji-f 位审计**（见 C4）。在 package/*.h 里建一张完整的位表，再决定回收哪些位，或者增加 `wuji-f2=`。

0.4 **记录维护**（见 C8）：input 改为 implemented；更新 bluetooth 的波特率和 audio 的音调结论；新建 usb 区（50e31bf、apfs-104）；把蜂窝区的 inputs/findings 写进去（gap-cellular §9）；加入硬件清单（AW8693x、DP、PMK8850 RTC、笔 0x0210）。

0.5 **需要用户用 adb 只读采集的数据**（本任务不执行）：
- modem.mdt/.bNN、modem_dtb.mdt、ipa_fws 的文件清单和哈希，写进 proprietary-files.txt，文件本身不进仓库；
- modemst1/modemst2/fsg/fsc 分区表；用户先自己做私有备份；
- 5 秒前的 Android dmesg（PAS id、rmtfs 地址、tftp/pd-mapper/servreg 相关行）；
- Android 运行时的 QRTR 服务列表；
- IPA 版本寄存器。

### 批次 A：把"修好"做完（P0，1-3 次开机）

- **种子：** 第一次开机就用新种子，并加 `data-reset=1`。这时还没有蓝牙配对，Wi-Fi 密码本来也存不下，所以几乎没有损失。
- **Wi-Fi：** 用 0x2600af 加上已合并的 WCN 电源 owner。用户在 设置 > Wi-Fi 里手动加入网络，检查 WPA2、DHCP、DNS 和网页访问；MSI 的 SPI 141 若能投递就切到中断，否则继续轮询。
- **蓝牙：** 走 qbt_geni（SE DMA 加 UART 中断，3.2 Mbaud），添加 bluetooth DT 节点和官方 bluetoothd 运行时（QcaBluetooth a474093）。检查点依次是：设置里能打开蓝牙、能扫描、AirPods 配对、A2DP。
- **音频：** 让 ShengAudio 服务在插件 Initialize 之前发布，或者让插件重新连接。检查点：StartIO 被调用，锁屏声能播放。
- **顺带：** PMK8850 RTC 只读读取（照 pudding_keys.c）。只打日志，不设置系统时间。
- **怎么区分是哪个功能出的问题：** 0x1 串口日志，加上各功能自己的"next: first access to X"行。

### 批次 B：USB 身份通道与侧载（P1，1 次开机）

- **USB 模式：** wuji-f 去掉 0x1，加上 0x100。这样会失去 USB 串口控制台，改用 idevicesyslog 和 BootLog/diag-export 看日志。
- **AppSync：** `[payload.runtime]` 打开 appsync，并加 `appsync=1`。先确认打开 runtime 不会让音频插件被再拷一份（apfs-125 出过"第二份插件让 audiomxd 打转"的问题；`audio_system_plugins = []` 要保持）。
- **检查点：**
  - Mac 上出现 Trust 弹窗，配对成功；
  - 用 `scratchpad/muxq.py` 只读核对 lockdown 值：UniqueChipID 等于种子、ChipID 是 0x8142、ActivationState 是 Activated、SerialNumber 为空，只记录通过或失败；
  - installation_proxy 和 afc 能启动；
  - 一个未签名的 arm64 测试应用能安装、能启动、重启后还在；
  - 读一次 `kern.unixnu_fairplay_diag` 作为基线（预期 aes_registered=1，0x899 使用次数为 0）。
- 这一批也给后面所有批次提供不依赖串口的日志通道。

### 批次 C：电源与温控（P1，2 次开机，休眠单独一次）

- **C1：**
  - 温控压力等级（sheng ThermalLevel.cpp，mTPL）+ GPU DCVS（参照 sheng 的 GMU busy 计数器调频，取代固定 500 MHz）+ 低电量关机的只读演练（只打日志，不真关机）；
  - 和批次 A 剩下的音频项（麦克风 TX 宏）放在同一次开机。
- **C2（单独一次）：** 官方 platform-sleep=1（ArmCpu 挂起、唤醒源；先用 `platform-sleep-wake-after=` 定时唤醒），然后再试电源键唤醒。先决条件是按键改成中断驱动（porting.toml power next_action）。这一批容易卡死，wuji-autoreset 要保持打开。

### 批次 D：QRTR 共享层（P2，1-2 次开机）

- 把 sheng 的 QcomQrtr.c 和 ShengQrtr.c 搬进 wuji，按 C4 的位审计结果分配一个位。同一套代码给 ADSP（传感器）和以后的 MPSS 共用。
- **D1：**
  - ADSP 上的 IPCRTR 和服务定位器起来，WujiSensors 改成服务 400 的 QRTR 客户端（wuji-f 0x40）；
  - 同一次开机里只读探测 MPSS：对 PAS id 4、0x26、0xf 调用 `pas_is_supported`，只记录结果（gap-cellular 第 1 步）。
- **D2：** 让 sensorspd 静态域起来（没有参考实现，风险高）。检查点：加速度计 10 Hz 数据，自动旋转。

### 批次 E：媒体（P2，可以和 C1 或 D1 合并）

- 触觉：AW8693x，I2C 0x5a，按 C6 重新做寄存器。
- 视频硬解：sheng 的 QcomIris 针对 SM8550 的 VPU，SM8850 是新一代，需要先核对 DT 和固件名。先只做探测。
- 手写笔：GT9976N 的 0x0210 报告接入 HID 数字化仪。

### 批次 F：Apple ID 研究（P2，前置是批次 A 的 Wi-Fi、批次 0 的种子、批次 B 的 USB 日志通道；3-5 次开机）

- **F1：** 不打开任何守护进程。只做两件事：把 0059 推广成通用的 `vmm-hide=<list>`（照官方 macos-vmm-present-proc-filter 的语义，backboardd 作为列表里的一项）；把 FairPlayIOKit 加进 24A446 的 prelink roots（照 XnuPrelink 8e17466 的方法逐个审查内部 +addend 绑定点，并更新 wuji-prelink-regression.json）。检查点：开机不退化，诊断里能看到 vmm-hide 命中。
- **F2：** 只重新打开 adid。检查 SpringBoard 能出第一帧。
- **F3：** 再打开 fairplayd.A2。如果它仍然一启动就退出，就用 0x899 计数和 `last_unsupported_selector` 找出它要的选择子。只在软件里支持 UID 类的每设备选择子，GID 类继续拒绝。
- **F4：** 用户本人在 设置 > 登录 里输入密码和双重认证码（我们不经手密码）。从日志里抓 akd 的 Anisette、AuthKit 和 IDMS 相关行。
- **预期上限：** 最好也只能做到和 sheng macOS 一样，即登录成功，但 BAA 和 iCloud 钥匙串失败。porting.toml 里照 sheng 的写法记下这些限制。
- **要先告诉用户的风险：** 在非 Apple 硬件上登录真实账号，可能违反 Apple 条款，账号可能被要求额外验证。是否登录由用户决定。
- **可回报上游的部分：** iPadOS profile 的 FairPlayIOKit prelink（官方 iPadOS 也缺）。

### 批次 G：蜂窝长线（P3，按检查点推进，估计数月）

前置：批次 D 的 QRTR 已经可用，批次 0.5 的只读采集已经完成。

1. **G1 MPSS 启动**（单独的位，默认关）：AOSS load_state、CX/MX/MSS 投票、把 DSM 和 rmtfs 区域分配给 MSS、先加载 DTB 再加载主镜像、等 SMP2P ready。检查点：60 s 内没有 fatal。
2. **G2 rmtfs 和 QMI 冒烟测试：** rmtfs 从 UFS 读 modemst1/2，**所有写入只留在内存里**。检查点：DMS 返回 IMEI（只在本机日志里出现）；UIM 报 SIM READY；NAS 显示已注册。完成后 GNSS 的 LOC 服务也可以开始做。
3. **G3 go/no-go：** 反汇编并做一次测试开机，确认 27 的 ABM/BBUpdater/CommCenter 是否还保留 Mav 路径，同时重新推导 UserClient 选择子。
4. **G4 IPA v5：** 用 gen_ipa_data.py 的方法从 Linux 的表生成 v5 数据，完成 GSI（PAS 0xf）和 QMAP。检查点：内核里能 ping 通。没有任何现成实现可以参考，这是最大的风险。
5. **G5a**（G3 通过时）：接入 QcomBaseband。CommCenter 移出 lite 列表，用开关控制。本地准备 Mav bbfw（Apple 资产，不进 git）和重新定位后的 postponement 分支补丁。沿用官方的占位芯片 ID 和占位序列号，**永远不要发给 Apple TSS**。
6. **G5b**（G3 不通过时）：改走以太网式接口 + 本地 DHCP（sheng ShengEthernet 的模式）。只有数据，设置里没有蜂窝页面。
7. **以后再做：** 飞行模式、调制解调器崩溃恢复（SSR）、IPv6、APN、双卡、SAR（发射测试时间要短）。eSIM 最后做；凡是需要 Apple 每设备凭证的步骤都不做。通话和短信在 iPadOS 上不适用。

### 批次 H：机会项（P3-P4）

USB 主机模式（Apple xHCI 外设枚举）、DP-Alt 外接显示（DT 里有 sde_dp 和 altmode）、相机、AirDrop/AWDL（只有 sheng macOS 源码）。NFC（DT 里有 st21nfc）在 iPadOS 上没有用户功能，不做。

---

## 4. 身份 / 序列号：最终口径（直接回答"要不要兼容序列号逻辑"）

| 项目 | 官方做法 | wuji 怎么做 | 是否合规 |
| --- | --- | --- | --- |
| ECID 位置（`/chosen/unique-chip-id`） | 用户自选的软件种子，或本机高通芯片序列号（erhai）；不进任何仓库 | 换成本机 soc0 序列号（批次 0.1） | 合规，前提是**不**取自任何真实 Apple 设备 |
| UDID、IOPlatformUUID、MAC、AKS 密钥、FairPlay 0x899/0x8a4 | 全部由种子派生 | 已经照搬 sheng | 合规 |
| SerialNumber、MLB、region-info | **不发布** | 不发布。如果以后某个守护进程因为序列号为空而崩溃，先记录崩溃再处理；必要时用明显不可能是 Apple 序列号格式的合成串，并先向上游提出 | 合规 |
| 型号（iPad17,3/J820/J120AP、chip-id 0x8142） | 机型类常量 | 一致 | 合规 |
| 激活 | development-fused /chosen 四元组，走原生路径，不联系 albert | 一致 | 合规 |
| 基带芯片 ID / 序列号 | Mav16 类常量 + 固定占位值 0x0c0ac42b | 照用 | 合规 |
| IMEI、ICCID、IMSI | 本机调制解调器和 SIM 的真实值 | 只读，只在本机显示，不提交、不外传；EFS 写入只留在内存 | 合规 |
| 真实或借来的 Apple 序列号/ECID/UDID/IMEI、激活记录或票据、ADI/BAA 材料、TSS 个性化 | 官方都不做 | **不做** | 不在范围内 |

---

## 5. 依赖关系（简图）

```
批次0(种子/位审计/记录) ─┬─> 批次A(Wi-Fi设置, BT, 音频) ─┬─> 批次F(Apple ID 研究)
                         │                                │
                         └─> 批次B(USB 0x100 + AppSync) ──┘
批次C(温控/休眠)：独立
批次D(QRTR) ─┬─> 传感器
             └─> 批次G(蜂窝) ─> GNSS
```

## 6. 风险登记

- **命令行和 wuji-f 位都快满了**（C4）：所有新功能都卡在这里，必须先做位审计。
- **换种子会让持久 Data 的钥匙包失效**：所以要在第一次蓝牙配对前换。
- **0x100 和 0x1 互斥**：开 USB 设备模式就看不到实时串口日志。批次 B 之后，依赖 idevicesyslog 和 diag-export。
- **休眠容易卡死**：单独测，并保持 autoreset。
- **在 Gunyah 下给 MPSS 分配内存，以及 IPA v5**：都没有任何参考实现。
- **iPadOS 27 的 ABM Mav 路径**：G3 是 go/no-go 点。
- **Apple ID**：sheng iPadOS 已经失败过；另外有账号风控风险，由用户自己决定。
- **规则：** 只读调研、不刷写、不提交，Apple 资产不进 git；不经手任何密码；不使用任何真实 Apple 设备身份。
