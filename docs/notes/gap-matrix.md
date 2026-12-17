# wuji 功能差距矩阵（官方/参考机型 vs wuji）

生成日期 2026-12-16。只读调研：未写设备、未刷写、未提交。

## 数据来源与版本

| 简称 | 路径 / 记录 | 版本 |
| --- | --- | --- |
| sheng | `refs/UniXNU-sheng/porting.toml`（Xiaomi Pad 6S Pro，SM8550，iPadOS 27.0.1 24A446 + macOS 27.3 26C5035r 覆盖） | 639d6a0（2026-12-12，已 fetch，与远端一致） |
| aston | `refs/UniXNU-aston/porting.toml` + README（OnePlus Ace 3，SM8550 手机，iOS 27 / iPhone17,2 身份） | b8832d7（2026-11-14） |
| pudding | `refs/UniXNU-pudding/porting.toml` + `docs/BRINGUP_STATUS.md`（Xiaomi 17，SM8850，iPadOS 17.7.11 21H461） | 6571dfc（2026-12-11） |
| UniXNU | `UniXNU/docs/porting/*.md`、`docs/guide/*.md`、`docs/concepts/security.md`、`drivers/*`、`scripts/unixnu/*` | 46e7331（2026-12-12） |
| 其他记录 | `UniXNU/docs/.vitepress/device-records/*.toml`（176 份） | 同上 |
| data-a-live | `refs/data-a-live/README.md`（pandora，SM8850，iOS 16.7.16，已归档） | d2c7089 |
| wuji | `wuji-align/porting.toml`、`board.toml`、`git log`（align/official） | 116f4cb（2026-12-16） |

图例：**DV** = 设备上验证；**部分** = 设备上有部分结果；**源码/主机** = 只有源码或主机测试；**无** = 未做；**N/A** = 硬件没有或不适用。
"其他"一列只列结果最好的记录。sheng-* 的 fork 记录基本是 sheng 结果的复制，只在有独有结果时单独列出。

---

## 1. 功能矩阵

### 1.1 连接

| 功能 | sheng | aston | pudding | 其他重要记录 | wuji 现状 |
| --- | --- | --- | --- | --- | --- |
| Wi-Fi 进入设置（打开开关、扫描、WPA2 加入、DHCP、上网） | **DV**：可开关 Wi-Fi、扫描 SSID、WPA2 加入、DHCP、收发流量、送达加入结果（porting.toml:834 network；reports/ipados27-wifi-association.md）。限制：系统存不下网络密码，每次重启都要手动重新加入（UniXNU docs/porting/network.md:116）。`wifi=5` 走主线 cfg80211/mac80211/ath12k，加上 wpa_supplicant 2.12 | 部分：WCN7850 进入任务模式，QMI 有应答，加载板级数据时 MHI 出现 SYSERR（network findings，iOS boot 9） | 部分：wifid/wifip2pd 启动，19 轮扫描，每轮 20-32 个 AP；设置里的 WPA2 加入/DHCP 是下一步（porting.toml network limits） | starlte（iOS 16.5）**DV**：WPA2 加入、DHCP，并从 iOS 设置里加入（starlte.toml:242）。gts7xlwifi：Wi-Fi + Safari + 钥匙串可用（gts7xlwifi.toml:17 configuration） | 部分：官方 Ath12kWifi + WCN7860 补丁，固件就绪，WMI 起来，en0 在 95.6 s 时 up（116f4cb）；apfs-117 用 supplicant 时自动加入轮次看到 25-48 个网络，连续 600 s 干净（porting.toml network 约 l.377）。**设置里尚未加入过网络**，MSI 仍在轮询 |
| AirDrop / AWDL | 源码/主机：macOS 的 awdl0 接口 WifiAwdl.cpp，8 套 ASan/UBSan 主机测试；"未在硬件上运行"（porting.toml:834；PR #178） | 无 | 无 | 无 | 无 |
| 蓝牙（bluetoothd、配对、A2DP） | **DV**：AirPods Pro 配对、重启后回连、A2DP 正常音量和音质、降噪控制、电量（porting.toml:757，bluetooth 区，status device-verified）。限制：HFP/SCO 通话/麦克风、休眠唤醒未测；需要 Apple 厂商命令的功能不可用（porting.toml:685） | 源码/主机：BluetoothProbe UART14 + DMA，未做设备验证 | 无 | gts7xlwifi **DV**：bluetoothd 已连接，设置里能打开蓝牙（gts7xlwifi.toml:184） | 部分：QCA 固件 brhbtfw20.tlv + nv 已下载，3.2 Mbaud（390db98），与 Wi-Fi 共用一个 WCN 电源 owner（a848257）。**HCI 尚未接到系统，bluetoothd 未连接，没有 BT DT 节点和运行时**（porting.toml bluetooth limits） |
| 蜂窝：调制解调器启动 / QMI / SIM / 注册 / 数据 | N/A（只有 Wi-Fi 的平板） | 未做：CommCenter 保持关闭（storage findings："CommCenter stay off"） | 无 | 官方组件 **QcomBaseband**（Coachz：SC7180，IPA v4.2，iOS 17 21H461）：显示 IMEI/ICCID，LTE 漫游注册，运营商和信号格可见，蜂窝 IPv4 能打开网页；eSIM 页面显示不完整；IPv6、APN 编辑未完成（docs/porting/baseband.md §4）。**pong**（SM8475，iOS 18.6.2）：真实 SIM 身份、网络注册、IPv4/IPv6 WAN、纯蜂窝 HTTP 200；IMS 物理注册成功；通话/短信未完成（pong.toml:17，native-root-source 区） | **无**："No cellular work has started"（porting.toml cellular，status planned）。TB324ZC 硬件上有调制解调器 |
| 通话 / 短信 / VoLTE | N/A | 无 | 无 | pong：IMS 已注册，但 VoLTE=false，通话/短信尚未通过验证（pong native-root-source limits）；没有任何记录完成通话或短信 | 无 |
| eSIM | N/A | 无 | 无 | QcomBaseband coachz_bb_esim.h：设置里出现 eSIM，配置文件下发未验证（baseband.md §4） | 无 |
| GPS / 定位 | 无 | 无 | 无 | 没有记录做到 GNSS 定位。zizhan 解决了 locationd MIG 卡死，出现了定位权限提示，但没有定位结果（zizhan.toml）。gts7xlwifi 发布了 locationd 读取的运动 HID usage（只有姿态） | 无（SM8850 上 GNSS 由调制解调器 MPSS 提供，依赖蜂窝这一层） |

### 1.2 媒体与传感器

| 功能 | sheng | aston | pudding | 其他重要记录 | wuji 现状 |
| --- | --- | --- | --- | --- | --- |
| 音频输出（扬声器，系统声音） | **DV**：iOS 下播放和录音从一开始就流畅，主机时钟 19.2 MHz 修正，6 路功放 PLL 锁定（porting.toml:930）。限制：部分声音刺耳，没有扬声器 EQ/保护（porting.toml:903）。HAL 插件来自 hal/、build-sheng-audio-hal.py | 无（ADSP 只做了 sheng-adsp=2 启动） | 无（计划中：ADSP + 双 CS35L43） | starlte **DV**：iOS 声音经 ABOX + MAX98512 输出（starlte audio）。gts7xlwifi **DV**：扬声器（没有 CSPL） | 部分：**ADSP 已运行，扬声器播出了第一声测试音**（e2c95fe）；AW88480 功放有应答（3dd3730）。官方 ShengAudio 服务和 HAL 插件已构建但没有连上：apfs-127 中插件比服务早启动，StartIO 从未被调用（porting.toml audio） |
| 麦克风 / 录音 | **DV**：AMIC3 → ADC2，48 kHz 单声道，200/200 个周期（porting.toml audio + read-sheng-log.py） | 无 | 无 | gts7xlwifi **DV**：在语音备忘录里录音并回放（gts7xlwifi.toml:167） | **无**：插件输入只读到静音（audio limits） |
| 蓝牙音频路由 | **DV**：A2DP（AirPods）；在 audio_system_plugins 中加入 BTAudioHALPlugin | 无 | 无 | — | 无（BT HCI 未接通；BTAudioHALPlugin 重复加载的问题已在 apfs-125 修复） |
| 相机 | 无 | 无 | 无 | **starlte DV**：前置相机以 30 fps 流入系统相机 App 预览，没有 ISP 固件（starlte.toml:373）。gts7xlwifi：CMIO 扩展 t970camerad 还在开发，下一步在 FaceTime 里选择相机（gts7xlwifi camera）。data-a-live 认为苹果 ISP 接口很难接到高通相机上（README 表格） | **无**：`disable-jobs=com.apple.cameracaptured`（board.toml:105） |
| 手电 / 闪光灯 | 无 | 无 | 无 | dby-w09：AppleH6CamIn + ADT `/product/camera/flash`，让控制中心出现手电按钮（dby-w09 power findings） | 无 |
| 加速度计 / 陀螺仪 / 自动旋转 | 无：平板加速度计不可用，铰链角度只靠霍尔传感器判断（porting.toml:468） | 无 | 无 | gts7xlwifi：发布 accel/gyro/orientation HID（0xff00 usage 3/9），backboardd/locationd 会去匹配，**但数据是伪造的**，真实传感器需要 SLPI FastRPC（gts7xlwifi.toml:198）。oneplus13t-shad0w23333：完成标准只写了，没有结果 | **无**：WujiSensors.c 作为 QMI 服务 400 客户端，等待 ADSP 的 SEE；sensorspd 静态域没有 owner（porting.toml sensors，status planned） |
| 环境光 / 自动亮度 | 无 | 无 | 无 | 没有记录完成 | 无（依赖传感器） |
| 手动亮度 | **DV**：AppleARMBacklight，CoreBrightness 需要 backlight-marketing-table；vmm-present 会让 CoreBrightness 选到 VMBLControl，所以 BacklightMode.m 把 backboardd 改到 mode 1（porting.toml:319） | 无（DCS 亮度未移植，见 README） | **DV**：PuddingBacklight（DSI0 Video Mode） | data-a-live、diting：可用 | **DV**：WujiBacklight，DSI0 DCS 0x51，backboardd 认为是物理平台（c8a814c；porting.toml display） |
| 刷新率 | 120 Hz 时序请求（README） | — | **DV**：120 Hz DPU 零拷贝扫描输出 + GPU fence 同步 | data-a-live：120 Hz 下约 110 fps | **DV**：120 Hz 面板刷新（390db98）；DPU 直接扫描输出（wuji-f 0x80000）未在设备上跑过 |
| 触觉反馈 / 振动 | 无 | 无 | 无 | starlte **DV**："vibration felt"（starlte.toml:292）。apollo：经 AW8697 振动。pclm10：AW8697 探测通过。gts7xlwifi：触觉可用（README） | 无（硬件马达尚未清点） |
| 视频解码（VideoToolbox） | **DV（部分）**：QcomIris VPU，VT 交出 60 帧带画面的帧；HEVC 媒体会话大量失败（0x01000005）；没有编码器（porting.toml:1557/1565，video 区） | 无 | 无 | — | **无**（没有 Iris/VPU 驱动） |
| Metal | "翻译 Metal"：Adreno740 + AdrenoMetal（Turnip + metal2vulkan），系统界面由 GPU 合成；用 cryptid 0 跑第三方 Metal 应用还在待办（porting.toml:564） | 继承 sheng，未验证 | **DV**：Adreno 840v2 Metal，0 次 GPU 故障，有毛玻璃效果 | data-a-live：NativeMetal + metal2vulkan，部分格式会少画。**没有任何记录有原生 AGX Metal**，都是走翻译 | **DV**：翻译 Metal（pudding_gpu=15，wuji-gpu-metal=1）；GPU 调频器 gpu-hyper 默认开启（wuji-f 0x10），222–1300 MHz（wujistore-tcp-2：480 s 内 178 次切换，无复位）；还没有 IFPC |

### 1.3 系统、账号、身份

| 功能 | sheng | aston | pudding | 其他重要记录 | wuji 现状 |
| --- | --- | --- | --- | --- | --- |
| 跳过设置 / 激活状态 | **DV**：skip-setup 工具；/chosen 写入 development-fused 属性（certificate-production-status 0、security-mode 1），让 mobileactivationd **不需要激活记录**就走原生激活路径（docs/guide/skip-setup.md:76-85）。不联系苹果激活服务器 | 同 sheng | pudding_skip_setup=1（BRINGUP_STATUS） | yunluo：显示了激活界面 | **DV**：skip_setup_tool + `--build=24A446`（board.toml:98-99），使用 profile 中的 ADT 安全属性 |
| 锁屏密码 / 钥匙串 | 无密码：aks-sls=3 表示没有设密码（docs/drivers/apple-key-store-state.md:13）。软件包装密钥让钥匙串可用，蓝牙配对密钥依赖它（porting.toml:683） | 同 | — | gts7xlwifi：钥匙串可用（configuration 区） | aks=1、aks-sls=3（board.toml:105）；钥匙串依赖的 AppleKeyStoreState 已选中 |
| Face ID / Touch ID 替代 | 无；biometrickitd 无对应实现。BAA 需要 SEP 密钥：SecKeyCreateRandomKey 失败，错误 -26275（porting.toml:1284） | 无（biometrickitd.pearl 关闭） | 无 | 没有记录实现生物识别 | 无（不在范围内：SEP 绑定） |
| Apple ID / Apple 账户登录 | **macOS 27.3 DV**：SoftwareAES 选择子 0x899 + 预链接 FairPlayIOKit + vmm-present 进程过滤（vmm-hide=adid,fairplayd,fairplaydeviceidentityd,akd）之后，fairplayd 保持运行，akd 报告 Anisette 成功，**Apple ID 登录完成**；BAA 仍然失败，iCloud 钥匙串加入不了（IDMS 401，machine ID 不在账户列表里）（porting.toml:1284，diagnostics 区 kern.unixnu_fairplay_diag）。**iPadOS 27**：fairplayd.A2 和 adid 保持关闭，两者都打开时 SpringBoard 启动不完（porting.toml:779） | 无 | 无 | sheng-mataht（macOS 26.5）：App Store 能打开，没有记录登录 | **未测**：wuji 已带 SoftwareAES 和 wuji-vmm-hide=1（package/BootWatchdogPolicy.c:71-77，同样隐藏 adid、fairplayd、fairplaydeviceidentityd、akd），还没在 iPadOS 上做过 akd/Anisette 测试 |
| iCloud（钥匙串同步、照片等） | 无：iCloud 钥匙串无法加入账户（同上） | 无 | 无 | 无 | 无 |
| App Store 商店应用（FairPlay 加密） | 无："不提供 FairPlay 解密和 App Store 账户授权"（docs/concepts/security.md:100） | 无 | 无 | data-a-live：大部分 App Store 应用打不开，解密需要 SEP（README 表格） | 无 |
| 安装侧载 / 未签名 IPA（AppSync） | **DV**：payload.runtime.appsync + appsync=1；未签名的 arm64 应用可经 USB 安装、能启动、重启后还在（security.md:107；porting.toml:777；`/usr/libexec/unixnu-appinst`） | 无 | 无 | diting：Sileo（runtime-fixes 叠加层） | **无**：`[payload.runtime] enabled = false`（board.toml），没有 appsync=1；owner-staged-apps=1 只是系统应用的 union 视图 |
| 推送通知（apsd） | 无记录 | 无 | 无 | e5：apsd 写盘遇到 ENOSPC；opi5plus：apsd 每 10 s 崩溃一次。没有记录做到推送 | 无 |
| FaceTime / iMessage（identityservicesd） | 无 | 无 | 无 | 多数记录为了启动关掉 identityservicesd（docs/guide/skip-setup.md:94）；gts7xlwifi 只打算用 FaceTime 来选相机 | 无（不在范围内，见 §2.4） |
| USB 设备模式（连 Mac：信任、配对、AFC） | **DV**：Mac 识别为 05ac:12ab，USB 3 下 10 Gbps；屏幕上出现信任提示，配对后启动 installation_proxy/afc（porting.toml:778，QcomDwc3） | 无 | 部分：CDC 在 Windows 上报 Code 43 | diting：识别为 iPhone 05ac:12a8，lockdown QueryType 有回复，配对未确认 | **DV**：Apple USB 协议栈（xDCI）以 iPad 身份和 Mac 配对（50e31bf，wuji-f 0x100）；另有 USB 串口控制台 |
| USB 主机模式（U 盘、键盘、网卡、Hub） | 部分：Apple xHCI 能完成命令，外设枚举未验证（porting.toml:779） | 无 | 无 | orangepi5：控制器能启动，没有接设备 | **无** |
| 外接显示器（DP-Alt / HDMI） | 无 | 无 | 无 | opi5plus/orangepi5：HDMI 只是固件/文本输出的主屏，不是第二屏 | 无（硬件是否支持 DP-Alt 尚未确认） |
| 键盘保护套 / 实体键盘 | **DV**：WN8030 键盘套（keyboard=1，MiAuth 经 QTEE devauth），可打字、触控板和手势；没有挂起/恢复（porting.toml:459/493） | 无 | 无 | — | N/A（TB324ZC 没有键盘套触点）。软键盘靠触摸；蓝牙键盘依赖 BT |
| 手写笔 | 无 | 无 | 无 | gts7xlwifi：S Pen 还在开发；MobileNotes 能拿到 GPU，所以 PencilKit 有 Metal 设备。liuqin：完成标准里写了笔 | 无 |
| 触摸 | **DV**（Novatek） | DV（S3910） | DV（S3910P） | 多台 | **DV**：GT9976N 经 QUP4 SE0 GPI DMA，sheng 触摸核心（a27fe62、deef029）；porting.toml input 仍写 "planned"，**记录落后于实际** |
| 实体按键（电源/音量） | DV | DV（音量键对调） | DV（PMK8850/TLMM） | 多台 | DV：SPMI v8 PON + TLMM 101（957bbcd）；电源键目前只控制面板待机 |
| 休眠 / 唤醒 | macOS：platform-sleep=1（ArmCpu 挂起、唤醒源、看门狗喂狗、背光恢复），主机测试 + 作者设备上的定时唤醒（reports/macos-sleep-wake.md；docs/porting/power.md:355）。iPadOS：休眠时背光关闭未验证（porting.toml:321） | 部分：PSCI CPU_SUSPEND 空闲钩子，但没有核心真正挂起 | 无：S3/挂起未实现 | diting：电源键休眠/唤醒可用，但唤醒后屏幕闪烁（services124/125）；starlte：没有挂起 | 部分：只有面板待机 disp-standby=2（WujiDisplayStandby.cpp），sleep-disabled=1，没有平台休眠（porting.toml power） |
| 电池 / 充电信息 | **DV**：通过 DSP battmgr 读取 PD/PPS，显示电量、电流、温度、循环次数；限制：没有认证时只能 2 A，低电量关机会在 vnode_rele_ext 处 panic（porting.toml:949/981） | 部分：直接读 bq28z610 电量计 | **DV**：BQ27z561 | starlte/apollo：电量和充电状态可见 | **DV（只读）**：SOCCP battmgr 发布 100%（WujiBattery.cpp）；不能控制充电，没有电池健康度，低电量守护经 0087 关机（未上机）（power limits） |
| 温控 / thermalmonitord | 源码：thermal-level=1 发布 mTPL 压力等级（未在硬件上运行），LMh/TSENS 都有（porting.toml:947） | 部分 | 部分 | data-a-live：只按芯片温度降频，机身发烫 | **DV**：WujiThermalLevel（wuji-f 0x800000）发布 AppleSMCSensorDispatcher 的 mTPL，thermalmonitord 约每 5 s 读一次（b11a）；CPU 封顶仍是 patch 0011 |
| RTC / 自动时间 | board-clock 位（PMK8550 计数器 + SDAM 偏移） | — | **DV**：PMK8850 RTC | starlte：S2MPS18 RTC | 未记录（需要确认 PMK8850 RTC） |

---

## 2. 序列号 / 身份 / 账号：官方做法与边界

### 2.1 官方的身份输入
1. **平台种子 `unique-chip-id`**：由用户提供（8 位十六进制，`--unique-chip-id` / `UNIXNU_UNIQUE_CHIP_ID`），**不存进任何仓库**；构建出的镜像只能给这一台设备用（docs/porting/packaging.md:70-72；scripts/unixnu/payload.py:182-185；scripts/unixnu/devicetree.py:311-318）。它的用途：
   - 生成 `IOPlatformUUID`；没有它，gethostuuid 会一直阻塞，timed/locationd/电池页面会卡住（docs/porting/device-tree.md:173-185；zizhan.toml:307 原文是 "a software seed, not an Apple hardware identity"）。
   - SoftwareAES 用它派生每台设备自己的 0x899（FairPlay 本地状态）和 0x8a4（nonce）密钥，因为这块板没有硬件 UID（drivers/SoftwareAES/NativeAES.cpp:28-60）。
   - `native_aks_device_id`（钥匙串 / 蓝牙配对密钥，docs/porting/bluetooth.md:110）、蓝牙私有 MAC（sheng porting.toml:213）、显示和触摸 UUID（GopFramebuffer NativeLegacyDisplay.cpp:2187）。
2. **型号级身份**：ADT 的 `model`/`target-type`/`/product`/`chip_id`（MobileGestalt，见 docs/guide/mobilegestalt.md），例如 J120AP、ApChipID 0x8142，macOS 用 chip_id 6050（Mac17,11）。这是**设备类别**，不是某一台设备的序列号。UniXNU 源码里**没有**生成 `serial-number`、`mlb-serial-number`、`IOPlatformSerialNumber` 的代码（全库 grep 结果为空）。
3. **激活**：使用 development-fused 的 /chosen 属性，mobileactivationd 不需要激活记录就走原生激活路径（docs/guide/skip-setup.md:76-85）。**不联系 albert/苹果激活服务器，也不伪造激活记录。**
4. **基带"序列号"**：QcomBaseband 的 BHI/Sahara 返回一个**固定的占位 serial** `CBS_SERIAL 0x0c0ac42b`，注释原文是 "no real serial number leaves this machine"；chip id 0x009540e1 是 Mav16 Info.plist 中的基带芯片类别（drivers/QcomBaseband/baseband/coachz_bb_sahara.h:39-40）。BSP 0xb001 只是把同样这两个值再答一遍（coachz_bb_data.h:340-347）。调制解调器自己的 IMEI 和 SIM 的 ICCID/IMSI 是**设备和 SIM 卡本身的真实值**，不是苹果身份（baseband.md §3-4）。
5. **CommCenter 推迟票据（postponement ticket）**：被 pin 住的 CommCenter 没有苹果推迟票据时会挡住 Internet 上下文。官方的做法是用 `coachz_cellular_compat.py` 生成一份**经哈希校验的修补副本**，加上签名和 trust cache（baseband.md §4）。这是本地补丁，不伪造任何身份。
6. 其他记录明确写出了边界：diting/thor/pong-xz1c/rmx3551 记录 "No synthetic IMEI, activation, Apple fuse identity"。

### 2.2 是否符合我们的硬规则
- 上面第 1-6 项都**没有**复用或伪造任何真实苹果设备的序列号、ECID、UDID、IMEI。平台种子是我们自己选的值，型号字符串只表示设备类别，基带 serial 是固定占位。**符合规则，wuji 可以照做。**
- wuji 现状：已采用 unique_chip_id = "required"、chip_id 8142、J120AP 型号、skip-setup 和 SoftwareAES。对应官方第 1-3 项，**已经对齐**。

### 2.3 sheng macOS 的 Apple ID 登录：怎么做到的，我们能做到哪一步
- 机制：SoftwareAES 的 0x899 密钥从平台种子派生（不是苹果 UID），预链接 FairPlayIOKit，再用 vmm-present 进程过滤，对 adid、fairplayd、fairplaydeviceidentityd、akd 隐藏虚拟机标志。这样 Anisette 成功，Apple ID 登录完成。仍然失败的有：BAA（没有 SEP 密钥）、iCloud 钥匙串（IDMS 401，machine ID 不在列表里）。来源：sheng porting.toml:1284。
- 记录里**没有**提到使用真实序列号。用到的身份只有型号类别和我们自己的种子。
- 对 wuji（iPadOS）而言：sheng iPadOS 仍然关着 fairplayd.A2 和 adid，因为它们会让 SpringBoard 启动不完（porting.toml:779）。所以 iPadOS 上的 Apple ID 登录**官方也还没做到**。wuji 已经有同样的 vmm-hide 列表，可以在不使用任何真实身份的前提下尝试 akd/Anisette 这一步。过程中**不要处理用户密码**，登录必须由用户本人在设备上完成。

### 2.4 明确不在范围内（需要冒充真实苹果设备，或需要苹果签发的每设备凭证）
- 填写真实或"借用"的序列号、MLB、ROM、ECID、UDID，让 iMessage、FaceTime 注册或 IDS 通过验证：**不在范围内**。
- 伪造激活记录或 activation ticket、骗过 albert 激活：**不在范围内**（官方也只走 development-fused 的本地路径）。
- BAA、SEP 证明、Face ID / Touch ID 的 SEP 绑定、Apple Pay：都需要苹果签发给某台设备的密钥，**不在范围内**。
- 伪造 IMEI：**不在范围内**。调制解调器报告的是 TB324ZC 自己的 IMEI，只在本机显示，不提交、不外传。
- App Store 的 FairPlay 解密：官方明确不提供（security.md:100），**不在范围内**。

---

## 3. 蜂窝可行性笔记（SoC 带调制解调器，但 TB324ZC 很可能是纯 Wi-Fi 版：Android 日志里没有 MPSS 启动，ISubsysRadio 不存在）

- 官方路线是 QcomBaseband（docs/porting/baseband.md）。参考实现是 SC7180、IPA v4.2、iOS 17，控制面走 GLINK/QRTR 承载 QMI。SM8850 的调制解调器同样在 SoC 内部（MPSS 经 PAS 启动，控制面走 QRTR/GLINK），所以**控制面的架构可以复用**；数据面需要 SM8850 的 IPA 版本（v5.x）重写 GSI/IPA 配置，Coachz 的 `ipa/` 不能直接用。
- iOS 侧：需要 AppleBaseband* 类名、ABPInterfaceProtocol 通道、`/baseband` ADT 节点、`baseband-chipset` 和对应的 CommCenter job。参考实现在 iPadOS 根上用的是 J121AP/mav16；在 iPadOS 27 上，需要按选定 IPSW 的 ABI 重新确定 baseband-chipset 和 BBUpdater 固件（baseband.md §3.4-3.5）。苹果的 `.bbfw` 只从本地 IPSW 读取，不进 git。
- SoC/板级前置条件：MPSS 的 PAS 启动（可复用 wuji 已有、为 zap/ADSP 写的 SCM 单 owner 路径）、rmtfs/EFS（FSG 读取 modemst1/2/fsg 分区，只读）、SMP2P、IPCRTR（与传感器和音频共用）。
- 同 SoC 方向的参考：pong（SM8475，iOS 18）已在真实 SIM 上跑通注册和双栈数据，PongPlatform24 kit 和 `kits/PongPlatform24/NATIVE_IOS18E.md` 值得先读。
- 第一步（只读）：记录 TB324ZC 的 modem/fsg/modemst 分区和 MPSS 固件路径（porting.toml cellular 的 next_action 已写），并对照 baseband.md §1 的分层表做清单。

---

## 4. wuji 缺失项（按建议优先级）

1. 蓝牙 HCI 接入系统：qbt_geni 接口、BT DT 节点、bluetoothd/BlueTool 运行时（照 sheng 的 runtime），然后测试配对和 A2DP。
2. Wi-Fi 进设置：由用户在 设置 > Wi-Fi 手动加入网络，完成 WPA2、DHCP、流量测试；MSI 中断；网络密码不能保存（官方也存在此限制）。
3. 音频服务：ShengAudio 服务早于 HAL 插件发布，或者让插件重新连接；然后实现系统声音和 StartIO；最后补扬声器 EQ/保护。
4. 麦克风录音路径（WCD/DMIC 到 TX 宏）。
5. AppSync 侧载：`payload.runtime.appsync` + appsync=1，照 sheng 的配置。
6. 平台休眠/唤醒：官方 platform-sleep 路径。目前只有面板待机，sleep-disabled=1。
7. 传感器：先完成 ADSP 上的 IPCRTR 和 sensorspd，再接 SEE 服务 400，打通加速度计/陀螺仪/自动旋转/环境光/自动亮度。目前没有任何官方机型做到真实传感器数据。
8. 蜂窝：MPSS 启动、QRTR/QMI、SIM、注册、IPA v5 数据面，走 QcomBaseband 路线；然后是 eSIM、通话和短信（官方也都没完成）。
9. GPS/GNSS（依赖调制解调器 / locationd）。
10. 视频硬件解码：Iris/VPU + VideoToolbox，照 sheng QcomIris。
11. 相机：参考 starlte 用 CMIO/系统相机 App 的路线；目前 SM8850 上没有任何参考。
12. Apple ID 登录：在 iPadOS 上测试 akd/Anisette（SoftwareAES 0x899 + vmm-hide 已经具备）。由用户本人登录，不处理密码，不使用真实序列号。
13. iCloud、推送（apsd）、App Store 商店应用（FairPlay）：官方都没有做到，属于长期观察项。其中凡是需要每设备苹果凭证的部分不在范围内。
14. USB 主机模式和配件（xHCI 外设枚举）。
15. 电池写操作：充电控制、低电量关机、电池健康度。
16. 温控压力等级：thermal-level 发布给 thermalmonitord；GPU DCVS（目前固定 500 MHz）。
17. RTC/自动时间：确认 PMK8850 RTC，参考 pudding。
18. 触觉马达：先确认硬件，再参考 starlte/apollo 的 AW8697 做法。
19. 手写笔（若 TB324ZC 支持）；外接显示器（若支持 DP-Alt）。
20. AirDrop/AWDL：sheng 只在 macOS 上有源码，iPadOS 上没有任何参考。
21. 记录维护：wuji porting.toml 的 input 区仍写 "planned"，但触摸、按键、120 Hz 已在设备上可用，需要更新。

不在范围内（§2.4）：Face ID/Touch ID、BAA/SEP 证明、Apple Pay、FaceTime/iMessage 注册、伪造激活、填写真实苹果设备序列号/ECID/UDID/IMEI、App Store FairPlay 解密。
