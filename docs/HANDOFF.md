# wuji（Lenovo Legion Y700 TB324ZC）UniXNU iPadOS 27.0.1 移植交接文档

**更新：** 2026-12-17，基于 `align/official` @ `d65fae6`（已推送到 `origin`）。
**范围：** 本文档覆盖移植、构建、测试的完整流程，接手者按本文档即可独立工作。所有事实都对照过仓库、`porting.toml`、`board.toml`、`git log` 和 `~/code/unixnu/captures/`。没能核实的内容标注为 **【未核实】**。
**本仓库外的配套资料：**
- 设计和分析笔记：[`docs/notes/`](notes/)（43 篇，已脱敏）
- 与 ios-hyper 的逐项对比：[`docs/IOS_HYPER_COMPARISON.zh-CN.md`](IOS_HYPER_COMPARISON.zh-CN.md)（机主本人的文件）
- 移植记录（权威、最详细，英文）：[`porting.toml`](../porting.toml)
- 路线图：[`docs/PORTING_ROADMAP.md`](PORTING_ROADMAP.md)

---

## 0. 硬性规则（必须遵守）

1. **只做 RAM 启动测试。** 不刷写 `boot`、`userdata` 或任何持久分区。唯一允许的启动方式是 `adb reboot bootloader` 后执行 `fastboot boot <img>`。iPadOS 只写 `/data/unixnu/` 下几个预先 pin 好的文件（`ipados27-root.img`、`wuji-data.img`、`wuji-log.img`、`wuji-con.img`、`wuji-export.img`、`wuji-vroot.img`），写入时只按这些文件的 extent 直接访问 UFS。Android 数据不动，两个系统共存，不需要清数据。
2. **机密只放在仓库外。** 平台 seed（`UNIXNU_UNIQUE_CHIP_ID`）保存在 `~/code/unixnu/secrets/wuji-seed`，SoC 序列号保存在 `~/code/unixnu/secrets/wuji-soc-serial`。两个文件权限都是 600，**不打印、不提交、不写进任何文档或日志**。由 `scripts/wuji-seed.sh` 管理，用法见 2.5 节。换了 seed 以后，必须先用 Data-reset 镜像启动一次。日志和文档里也不要出现由 seed 派生的值：Wi-Fi MAC、BD 地址、UDID、ECID、IOPlatformUUID。
3. **专有固件和 Apple 二进制不进 git。** 包括 `captures/`、`addons/`、`seed/`、IPSW、OS 镜像、Data seed，以及 addon 里的 bluetoothd、installd、SpringBoard 副本等。仓库里只保存清单：文件名、大小、sha256（见 `proprietary-files.txt`、`firmware/*/manifest.json`）。
4. **不伪造真实 Apple 设备身份。** 只走 UniXNU 官方机制：本机 seed、开发熔丝 ADT、公开的机型常量 iPad17,3 / J820AP / chip-id 0x8142。不填别人的序列号、ECID 或 IMEI。
5. **官方优先，再按证据比较。** 任何子系统都先看 UniXNU 官方组件和文档（`UniXNU/docs/zh/porting/*`）以及官方设备仓库，包括 `refs/UniXNU-sheng`（iPadOS 27 参考）、`refs/UniXNU-aston`、`refs/UniXNU-pudding`、`refs/data-a-live`（同 SoC SM8850）、`refs/myron-device`（同 SoC）；elden 本地没有 clone。遇到问题先在这些仓库里搜同样的症状，有现成补丁就原样移植。官方方案和自己的实现不一致时，按证据判断：看真机是否验证过、是否正确、性能如何、是否好维护、是否适配 SM8850/Gunyah。保留更好的那个，并把理由写进 `porting.toml`。
   - **ios-hyper**（github `melvincarroz/ios-hyper`，同一颗 SoC 的 iOS 移植）：APSL-2.0 的代码可以直接复用，但要保留原版权和 APSL 声明，并在 `porting.toml` 里注明来源。它的 MIT 部分可以自由使用。**不能用**它的 `drivers/board/Peach*`（GPL-2.0-only，与 APSL 内核不兼容），也不能用它的 FairPlay / App Store 解密部分。
   - `hackios-redmi-k90` 只作功能对标，不看也不用它的代码。
6. **测试结论要分开写：**“内核自测通过”和“在 iPadOS 设置或 App 里可用”是两回事，不能混为一谈。

---

## 1. 项目概览

| 项 | 值 |
| --- | --- |
| 设备 | Lenovo Legion Y700 AI Infinite 5G，型号 TB324ZC，代号 `wuji`，DT `qcom,canoe` |
| SoC | Qualcomm SM8850-AC（Kaanapali/Canoe）：8 个 Oryon 核，cpu0-5 为 Aff2=0，cpu6-7 Prime 为 Aff2=1；支持 PAC，可跑 arm64e |
| 虚拟化 | XNU 运行在 Gunyah 之下（EL1），只用虚拟定时器（0005），timebase **19.2 MHz** |
| 内存 | 16 GB 版本。XNU 窗口为 `0xE0000000` 起的 312 MiB 加高位 `0x8C0000000` 起的 5 GiB；`owned_memory_size = 0x130000000`（约 4.75 GiB） |
| 显示 | Tianma RM693A0 OLED，1600×2560，DSC 命令模式。GOP framebuffer 位于 `0xFC800000`，stride 6400 |
| GPU | Adreno 840v2（chipid `0x44050a01`），GMU 在 `0x3d37000`，Adreno 有独立的 SMMU |
| 触控 | Goodix GT9976N，走 QUP4 SE0 的 SPI 和 GPI DMA |
| 无线 | WCN7860 “Peach v2”：Wi-Fi 走 PCIe0（17cb:110e），BT 走 QUP UART（3.2 Mbaud） |
| 音频 | ADSP（SCM PAS）加 2 颗 AW88480 功放，I2C 地址 0x34 / 0x37，走 PRI MI2S |
| 电池 | SOCCP battmgr（`wuji-battery=2`） |
| 目标系统 | iPadOS **27.0.1（24A446）**，arm64e，`xnu-12377.121.6`。机型 iPad17,3 / J820AP，ADT `chip_id 0x8142`，product model 字符串 `J120AP`（用于无 Home 键手势） |
| Boot 链 | ABL `fastboot boot`（header v0）→ Mu-Silicium UEFI（`uefi-wuji` `acca938`）→ DarwinBoot → XNU（payload FAT 作 ramdisk） |

### 1.1 仓库、分支和远端

- `origin` 为 `ssh://git@ssh.github.com:443/ixame/wuji.git`（github `ixame/wuji`，公开仓库）。
- **主线是 `align/official`**，HEAD `d65fae6`，已推送。`wuji/appsync`（b11b）已在 `9cf57b0` 合入；`wifi/official` 在 `e6ee75e` 合入。
- `origin/main`（`7b4a98b`）= `align/official` @ `d65fae6`，外加 3 个旧的 HANDOFF 提交。以后把本次的新 `docs/HANDOFF.md` 合进 `main` 时会在这个文件上冲突，**以本版为准**。
- 其他分支：`origin/uefi-wuji`（固件，镜像私有仓库 `ixame/uefi-wuji`）、`docs/porting-record`、`feat/software-aes`、`feat/official-data`。
- 规则：只推自己的分支，不 force push，不改写 `origin/main` 的历史。

### 1.2 本机目录布局（`~/code/unixnu`）

| 目录 | 内容 | 是否在 git 中 |
| --- | --- | --- |
| `wuji-align/` | **主工作树**（`align/official`） | 是 |
| `wuji/`、`wuji-appsync/`、`wuji-wifi/`、`wuji-aes/`、`wuji-data/` | 同一仓库的其他 worktree（`main`、`wuji/appsync`、`wifi/official`、`feat/software-aes`、`feat/official-data`）。`wuji-wifi` 曾用作批量测试的独立树 | 是 |
| `UniXNU/` | 官方框架 `UniXNU/UniXNU` @ `46e7331`（`board.toml` 中 `[package] unixnu = "../UniXNU"`）。构建产物在 `UniXNU/out/wuji/...` | 官方仓库 |
| `UniXNU-sm8850-common/` | SoC feed（`Sunshineix/UniXNU-sm8850-common` @ `01dc053`，社区仓库） | 外部 |
| `uefi-wuji/` | 固件源码 @ `acca938` | 外部（ixame） |
| `refs/` | 参考仓库：`UniXNU-sheng`（639d6a0）、`UniXNU-aston`、`UniXNU-pudding`、`data-a-live`、`myron-device`、`UniXNU-sm8550-common`、`GopFramebuffer`（f39d82b，含 PR #15 的 standby hooks）、`QcaBluetooth`、`Ath12kWifi`（1846d2d）、`LLM-Docs`、`songyuan-device`、`UniXNU-pma120`、`xlie-linux`、`pr-gop15`、`pr-sheng183` | 外部 |
| `captures/` | 每次启动的日志（`apfs-NNN-*`），**以及构建输入**：`wuji-gpu/fw`（gen80200 GPU 固件）、`wuji-logo/logo.bin`、`wuji-fw/{adsp,audio,bt}`、`wuji-wifi/fw/peach` | **否（专有文件）** |
| `images/` | 每个标签一个 `images/<label>/boot.img`（另有 hands-on 用的 `user.img`） | 否 |
| `addons/` | GPU/音频/BT/AppSync addon（`addon14/` = 当前使用的版本） | **否（含 Apple 二进制）** |
| `seed/wuji-data-24A446.dbr` | Data seed（由 make-data-seed 生成） | 否 |
| `secrets/` | `wuji-seed`、`wuji-soc-serial`（600） | **否（机密）** |
| `ipsw-24A446/` | 解密后的 OS 卷 `fs/043-68950-668.dmg`（系统）、`fs/043-69086-713.dmg`（SystemOS cryptex），以及抽出的 dyld cache | 否 |
| `build-state/` | `scripts/build/env.sh` 的状态目录：trust bundle、构建锁、`boots/` | 否 |
| `~/Downloads/iPad17,1,…_27.0.1_24A446_Restore.ipsw` | 完整 IPSW（11.65 GB），由 `UNIXNU_IPSW` 使用 | 否 |

**备份建议：** `captures/wuji-*`（构建输入）、`seed/`、`addons/`、`secrets/` 这四样丢了很难重建，请另外备份（加密）。

---

## 2. 环境准备

### 2.1 工具链

- macOS 主机，**Xcode 27.2**（`DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer`）。arm64e 的 xnu-12377 需要 Apple Clang，因为用到了 `__ptrauth(..., "authenticates-null-values")`；只装 Command Line Tools 不够。首次使用前运行一次 `xcodebuild -runFirstLaunch`。
- `python3` 必须是 3.11 或更高（要用 tomllib）。系统自带的 `/usr/bin/python3` 是 3.9，不能用。`scripts/build/env.sh` 会把 `/opt/homebrew/bin/python3.12` 链接成 `build-state/bin/python3`，并放到 PATH 最前面。
- Homebrew：`python@3.12`、`android-platform-tools`（adb/fastboot）、`libimobiledevice`、`ideviceinstaller`（`libusbmuxd`、`libimobiledevice-glue` 会作为依赖装上）。

```sh
brew install python@3.12 libimobiledevice ideviceinstaller
brew install --cask android-platform-tools
```

- 平板端（Android）要求：已解锁 bootloader，已 root（`adb shell su`），并且 `/data/local/tmp/pinfile` 已就位。pinfile 的源码在 `refs/data-a-live/tools/pinfile/pinfile.c`，用 `create`、`rawread`、`rawreadat`、`rawwriteat` 这些命令在 F2FS 加密层之下按 extent 读写 pinned 文件。
- **只有底部 USB-C 口能进 fastboot。** 侧面那个口在 Android 下能用 adb，但进 fastboot 后会掉线。

### 2.2 refs 获取

```sh
cd ~/code/unixnu/refs
git clone https://github.com/UniXNU/UniXNU-sheng.git            # 639d6a0
git clone https://github.com/MoyuZJ912/UniXNU-aston.git
git clone https://github.com/daisukiKaffuChino/UniXNU-pudding.git
git clone https://github.com/ShueiTsuki/data-a-live.git
git clone https://github.com/Typeun/myron-device.git
git clone https://github.com/UniXNU/GopFramebuffer.git           # checkout f39d82b
git clone https://github.com/UniXNU/QcaBluetooth.git
git clone https://github.com/UniXNU/Ath12kWifi.git               # 1846d2d (feeds.toml)
git clone https://github.com/UniXNU/UniXNU-sm8550-common.git
git clone https://github.com/melvincarroz/ios-hyper.git          # 只按第 0 节规则使用
cd .. && git clone https://github.com/UniXNU/UniXNU.git && git -C UniXNU checkout 46e7331
```

### 2.3 IPSW 和 OS 镜像

- 推荐做法：把完整 IPSW 放在 `~/Downloads/`。`env.sh` 会自动设置 `UNIXNU_IPSW`，UniXNU 的 `fetch`/`payload` 步骤直接读本地文件。
- 只需要单个成员时，用 `python3 scripts/build/fetch_os.py [MEMBER]`：通过 HTTP range 下载并做 AEA 解密，输出到 `UniXNU/out/ipsw/24A446/`。
- trust cache（`043-68950-668.dmg.aea.trustcache`、`043-69086-713...`）不存在时，`package27.sh` 会自动执行 `unixnu fetch`。
- stage 脚本的 `--os-image` 参数用 `~/code/unixnu/ipsw-24A446/fs/043-68950-668.dmg`（系统卷）。**【未核实】** 当初 addon 是不是用这个 dmg 路径构建的；报告里只记录了 bluetoothd 的输入 sha，与 QcaBluetooth 锁定的 `cfd94854…` 一致。

### 2.4 设备专有输入（captures，只读拉取）

都是从平板 `/vendor` 只读拉下来的：GPU `gen80200_{gmu.bin,sqe.fw,aqe.fw,zap.mbn}` 放到 `captures/wuji-gpu/fw`（`WUJI_GPU_FW`）；ADSP 镜像和 `aw882xx_acf.bin` 放到 `captures/wuji-fw/{adsp,audio}`；BT `brhbtfw20.*`、`brhbtnv20.*` 放到 `captures/wuji-fw/bt`；Wi-Fi Peach 放到 `captures/wuji-wifi/fw/peach`。另外还有启动 logo `captures/wuji-logo/logo.bin`。仓库里的清单会校验文件名、大小和 sha256。`wlan_mac.bin` 永远不 stage。

### 2.5 seed 初始化（`scripts/wuji-seed.sh`）

```sh
scripts/wuji-seed.sh                # 平板在 Android 下：只读 /sys/devices/soc0/serial_number，写入 secrets/wuji-seed，并标记 reset-pending
scripts/wuji-seed.sh --from-file F  # 序列号已经保存在文件 F（mode 600）里时用
scripts/wuji-seed.sh --status       # 只输出 seed: device|example 和 reset 是否 pending
scripts/wuji-seed.sh --reset        # 构建一次性的 Data-reset 镜像（data-reset=1 + sheng-rerun-migration=1 + autoreset 1500），输出 images/seed-reset/boot.img
#   → RAM 启动它一次（只能一次：每次启动它都会重新清空 Data），然后：
scripts/wuji-seed.sh --reset-done   # 清除 pending 标记，之后才能构建普通镜像
scripts/wuji-seed.sh --build        # 带 seed 构建普通镜像
. scripts/wuji-seed.sh --env        # 在当前 shell 导出 UNIXNU_UNIQUE_CHIP_ID（不显示值）
```

`WUJI_PACKAGE` 默认指向 `scripts/build/package27.sh`。seed 决定 AKS 包裹密钥、SoftwareAES 密钥、UDID、Wi-Fi MAC 和 BD 地址，所以 **seed 一变，旧 Data 上的 keybag 就失效**，必须先跑一次 reset。没有 seed 文件时，构建会退回到示例值 `0000000000000001`，并打印 `seed: example`。

---

## 3. 构建

### 3.1 构建脚本（已从 /private/tmp 迁入仓库：`scripts/build/`）

| 文件 | 作用 |
| --- | --- |
| `env.sh` | 设置路径默认值（`WUJI_HOME=~/code/unixnu`、`WUJI_STATE_DIR=$WUJI_HOME/build-state`、`WUJI_BOOTS_DIR`、`WUJI_BUILD_LOCK`），以及 python 3.12 shim、brew、Xcode、`JOBS`、`WUJI_FAST_REF=1`、`UNIXNU_IPSW` |
| `package27.sh` | 完整构建，是 CI `package.yml` 在本地的镜像：加锁 → 读 seed → 准备 trust → `scripts/package.sh --os 27` → `fix-wuji-prelink.py` → 重打 payload → splice |
| `fast-payload.sh` | 只重建 payload（改 boot-args 或 ADT 时用），复用上一次的 kernel。**【未核实】** 已和 package27 的 payload 步骤对齐，但还没在当前树上跑过 |
| `build-and-cycle.sh LABEL RUNS` | 构建，复制到 `images/LABEL/boot.img`，再跑 RUNS 次 `wuji-cycle.sh`，结果放在 `captures/LABEL-n`（用 `WUJI_W` 选 worktree，用 `LIMIT` 设等待秒数） |
| `fetch_os.py`、`replay_patches.py`、`zero-log-header.sh` | 取 IPSW 成员；严格模式 `git apply` 重放补丁系列（`replay_patches.py DEVICE UNIXNU SOC XNU_SRC`）；清空 BootLog 的头部块 |
| `scripts/dev/cc1.py` | 按内核的编译配方单独编译一个 `package/*.c(pp)`，改完先快速查错。需要先完整构建过一次 |
| `scripts/dev/usbcat.sh` | 抓 live USB 串口日志（仅 `0x1` 镜像） |
| `scripts/logtools/*` | 统一日志的只读拉取和解码，见 4.6 |

`package27-aes.sh` 和 `build-and-cycle.next.sh` 已经过时，没有迁入。

### 3.2 完整命令

```sh
cd ~/code/unixnu/wuji-align
WUJI_GOP_DIR=~/code/unixnu/refs/GopFramebuffer \
QCA_BLUETOOTH_DIR=~/code/unixnu/refs/QcaBluetooth \
WUJI_GPU_ADDON=~/code/unixnu/addons/addon14 \
WUJI_BOOT_OUT=~/code/unixnu/images/<label>/boot.img \
DEVICE_DIR=$PWD NO_COLOR=1 bash scripts/build/package27.sh 2>&1 | tee /tmp/package-<label>.log   # 日志可放任意位置
```

第二行输出必须是 `seed: device`。如果是 `seed: example`，说明 seed 文件不存在。增量构建（只改 `package/` 或补丁）大约 2–3 分钟。

| 变量 | 含义 |
| --- | --- |
| `DEVICE_DIR` | 要构建的 worktree，必须和 `UniXNU/`、`uefi-wuji/` 放在同一层目录 |
| `WUJI_GPU_ADDON` | addon 目录，里面要有 `gpuaddon.bin` 和 `owner-trust.bundle`。**不设的话镜像不带 GPU、音频 HAL、BT 用户态和 AppSync** |
| `WUJI_GOP_DIR` | GopFramebuffer 本地模块（f39d82b，panel standby 需要它；catalog 里锁定的 2bb3503 没有这些 hook） |
| `QCA_BLUETOOTH_DIR` | QcaBluetooth checkout（build-wuji-legacy-display-27.py 会用到） |
| `WUJI_BOOT_OUT` | 额外复制一份到这个路径。**建议总是指向 `images/<label>/boot.img`**，这是持久的位置 |
| `WUJI_BOOT_NAME` | `boots/` 里的文件名，默认是 worktree 名 |
| `WUJI_SEED_FILE`、`WUJI_SEED_ALLOW_PENDING` | seed 文件路径；在 reset-pending 状态下强制构建 |
| `WUJI_DATA_SEED` | Data seed，默认 `~/code/unixnu/seed/wuji-data-24A446.dbr` |
| `WUJI_GPU_FW`、`WUJI_BOOT_LOGO`、`ATH12K_WIFI_DIR` | 内核内嵌输入的路径（默认都在 `captures/` 下） |
| `WUJI_BUILD_LOCK` | 构建锁路径。同一台机器上所有构建共用 `UniXNU/out/wuji`，所以一次只能跑一个构建 |

**产物：** `UniXNU/out/wuji/ipados-27.0.1-24A446/wuji_ipados27/{boot/boot.img,kernel/kernel.macho,payload/payload.img}`，同时复制到 `build-state/boots/<worktree>.img` 和 `WUJI_BOOT_OUT`。旧脚本把产物放在 `/private/tmp/claude-501/s/402032631391/boots/`，那是临时目录，随时可能被清掉，不要依赖。

**可复现性：** 同一份源码构建两次，`kernel.macho` 字节完全相同，但 boot.img 不会相同。原因有三：payload FAT 的卷标时间戳；ADT 的 `/chosen/random-seed` 每次构建随机生成 256 字节，这是设计行为；UEFI FD 压缩段每次构建都会变（同一个旧脚本做的 apfs-136-gpu-A 和 C 之间也是这样）。比较两个镜像时，应该比较 `kernel.macho` 的 sha256。

### 3.3 GPU 表变体（`WUJI_GPU_VARIANT`，编译期参数）

`package/WujiGpu.c` 里的 `#define WUJI_GPU_VARIANT 0u`（约第 1300 行）由 3 个位组成：`1` = ACV perfmode 只在 ≥10687500 KBps 时启用；`2` = GMU 只用 off、475、700 三档；`4` = 15 档 GX 表（ios-hyper 形状）。`7` 就是 apfs-135 测的完整 kgsl 表。默认值 0 = legacy。设置 wuji-f `0x8000000` 时，不管编译的是哪个变体，运行时都强制回到 legacy。做二分时临时改这个 define，构建完再改回 0（apfs-136 就是这样做的）。启动日志里的 `[PUGPU] table:` 这一行会打印当前生效的变体。

### 3.4 补丁系列

`board.toml` 中 `patch_series` 的应用顺序为：`arch:patches/xnu/series`（75 个）→ `device:pre-os-series`（`platform-power-hook.patch`）→ `os:patches/xnu/series`（4 个）→ `device:patches/xnu-12377/series`（73 个），**一共 153 个**（以 `gpu-bisect-A.log` 的 `== patch 153` 为准；任务描述里写的“151”是旧数字）。设备系列第一个是 `arm64-sleep-hook.patch`，后面是 0001–0077，编号有空缺：0019–0021、0061、0064 已删除。文件名带 `sheng-`、`aston-`、`unixnu-` 的补丁是从官方原样移植的。

**启动、控制台、CPU**
- 0001 fbcon-console：GOP framebuffer 文本控制台
- 0002 dt-interrupt-null-guards：DT 中断属性缺失时不崩溃
- 0003 smp-oryon-aff2：MPIDR 掩码扩到 Aff2，Prime 核得以上线
- 0004 kernel-stack-shift：栈对齐的 shift 按真实分配计算（4K 内核）
- 0005 virtual-timer-only：Gunyah 下只用虚拟定时器
- 0011 sm8850-cpufreq：`wuji_cpu.c` 调频、温控和 governor，以及 `wuji_cpu_idle.c`
- 0013 ipados27-user-va-47bit：sheng 的 47 位用户地址空间和 SIGP 恢复
- 0014 cpu-started-check：调频线程只绑到已经运行的核
- 0015 cpu-log-interval：用 `pandora_cpu_log` 控制日志间隔
- 0040 clear-sigp：所有运行中的核都清除 SIGPdisabled
- 0041 sheng-sigp-reinit-assert（原样移植）
- 0042 early-watchdog：在 PE_init_iokit 之前就开始喂 Gunyah 看门狗（30 s）
- 0043 sheng-bringup-remainder：sheng bring-up 补丁里 0013 没带上的其余部分
- 0056 gpu-thermal-weak：GPU 温控占位为弱符号，B1 governor 遥测
- 0074 cpu-core-retention：PSCI `ret` 状态，由 `0x400000` 控制，**默认关**
- 0077 cpu-thermal-cache：缓存每次温控查询读到的温度，供 ThermalLevel 服务读取

**存储、根卷、Data**
- 0006 sm8850-ufs-root：UFS 驱动，从 pinned 根镜像启动
- 0007 bsd-apfs：内置只读 APFS
- 0008 mount-cryptex：挂载 Cryptex1,SystemOS
- 0009 var-tmpfs：旧的 tmpfs `/private/var` 路径，现在只在 `rd=wujiufs0` 下使用
- 0012 systemos-union-root：官方的 SystemOS union
- 0022 apfs-vget-path：按 object id 查路径（fsgetpath）
- 0023 ufs-128k-dma
- 0025 ufs-smmu-identity
- 0027 ufs-smmu-map：UFS DMA 走固件的 SMMU 上下文
- 0031 official-data-skeleton：给 usermanagerd 准备 Data 骨架
- 0033 var-owners-off
- 0036 official-storage：使用 `native-source-storage=1` 时，由 UniXNU owner 挂载 APFS Data seed
- 0049 ufs-command-slots：16 个命令槽（ShengUfs）
- 0053 ufs-slot-wait
- 0055 smmu-identity-export：触控 GPI DMA 借用 UFS 的一对一映射
- 0065 getfsstat-real-union-fsid
- 0066 dataprotect-create-class

**用户态兼容（主要来自 sheng/aston）**
- 0010 ipados27-abi：Darwin 26 ABI、4K 内核下的 16K dyld pager、`owner-dataprotect` 等
- 0045 sheng-launchd-job-policy
- 0048 sheng-staged-apps-union
- 0050 aston-migration-rerun
- 0052 sheng-ls-store-drop
- 0058 mgcache-reset：`wuji-mgcache-reset=1` 时清空 MobileGestalt 缓存
- 0059 backboardd-physical-backlight：`wuji-vmm-hide=1` 时只对 backboardd 隐藏 VMM，亮度调节因此可用
- 0062 sheng-wifi-launchd-cache
- 0063 sheng-wifi-association-event
- 0067 jetsam-footprint-ledger：被 memlimit 杀掉时打印内存明细
- 0072 sheng-vmwait-dyld-pager-source-release：修复 securityd 死锁
- 0073 unixnu-realtime-computation-clamp：修复 CoreAudio RT 线程被拒

**Addon 挂载和运行时**
- 0068 sheng-audio-addon-mount：把 HAL 插件以 union 方式挂上
- 0069 audio-quiesce：重启或 panic 前先关功放
- 0070 audio-stale-bundle：删除 Data 上残留的 BTAudioHALPlugin 副本
- 0071 sheng-bluetooth-runtime（gate `0x80`）
- 0075 sheng-appsync-runtime（gate `0x20000000`）
- 0076 sheng-appsync-user-trust

**诊断和自动复位**
- 0016 hold-reboot
- 0017 reboot-console-replay
- 0018 exit-crash-info
- 0024 exit-all-abnormal
- 0026 exit-summary
- 0028 quiet-after-hold
- 0029 exit-skip-sigkill
- 0030 exit-summary-why
- 0032 strace-snapshot
- 0034 renamex-swap-emulation：对预期内的失败调用做模拟
- 0035 ufs-log-autoreset：日志写入 `wuji-log.img`，到 `wuji-autoreset=<s>` 秒时自动复位回 Android
- 0037 console-file-watchdog：`wuji-con.img` 控制台镜像
- 0038 ufs-stall-report
- 0039 stall-from-read-path
- 0044 console-file-timestamps
- 0046 export-region：`wuji-export.img`，用于 diag 导出
- 0047 gop-virtual
- 0051 snapshot-retakes-screen
- 0054 console-video-off：首次 scanout 后让出屏幕，**不调用 gc_pause**
- 0057 console-logo：`wuji-console-text=0` 时显示 logo
- 0060 exit-fault-info：打印 `wuji-fault:` 的 pc、lr、far 和调用帧

### 3.5 内核命令行（`board.toml` `[payload] kernel_args`）

- 当前共 57 个参数，**992 / 1000 字节**（DarwinBoot 的缓冲区是 1024 字节，`payload.py check_args` 的上限是 1000）。wuji 的 XNU **不读 `PE_builtin_boot_args`**，所以新功能一律用 `wuji-f` 位控制，不再新增参数。
- 关键参数：`native-source-storage=1 native-ufs-root=1 log=1 data-persist=2`（Data 持久化）、`aks=1 aks-sls=3`、`vsync=120 vsync-fixed=1`、`pandora_cpu=2 smp=1 armcpu-spi-ipi=1 armcpu-ipi-clearpend=1 wuji-clear-sigp=1 armcpu-idle-latency-us=50`（**不要加 armcpu-self-ipi**）、`lite=1 disable-jobs=com.apple.cameracaptured`、`log-audio=1`、`wuji-autoreset=900`、`offline-hid-auto-home=200`、`wuji-touch=2 touch-hid=1`、`pudding_gpu=15`（**不能是 14**）、`wuji-gpu-metal=1 gpu-addon=1 fb-gpu=1 fb-bgra=1 pandora_gpu_perf=9`（固定 500 MHz）、`wuji-vmm-hide=1 wuji-battery=2 no-lc=1 wuji-f=0x25a201ae`。
- `[payload] size_mib = 144`。b11b 加入 AppSync 后，payload 文件到了 132 MiB；sheng 用的是 176。tablet 的 ABL 接受 192 MiB 的 ramdisk，256 MiB 不行，固件起不来；GPU addon 本身上限 64 MiB。

### 3.6 `wuji-f` 位表（32 位已全部用完，下一个功能需要回收调试位或者开第二个字）

| 位 | 名称 | 当前 0x25a201ae | 说明 |
| --- | --- | --- | --- |
| 0x1 | USB（CDC ACM 串口控制台） | 关 | 用于 live 内核日志（`/dev/cu.usbmodem*`）。**与 0x100 互斥**（同一个控制器，WujiUsbXdci 会拒绝两者同时开） |
| 0x2 | WIFI | 开 | Wi-Fi |
| 0x4 | AUDIO | 开 | 音频服务 |
| 0x8 | DISPLAY120 | 开 | DPU 调查，以及 120 Hz 路径的总开关（WujiDpu.c） |
| 0x10 | GPU_GOV | 关 | gpu-hyper：不设 `pandora_gpu_perf` 时启用 governor，设了则做 step test。都还没启动测过 |
| 0x20 | panel standby | 开 | `disp-standby=2` |
| 0x40 | SENSORS | 关 | 草稿 |
| 0x80 | BLUETOOTH | 开 | 包括 0071 运行时挂载 |
| 0x100 | XDCI（Apple USB 设备栈） | 开 | lockdownd 配对、installation_proxy、idevicesyslog |
| 0x200 / 0x800 / 0x1000 / 0x2000 / 0x4000 | XDCI_DRY / XDCI_UTMI / USB_AUDIT / USB_FAST / USB_LIVE_ONLY | 关 | USB 调查位（仍有代码读取，回收前先 grep） |
| 0x400 | AUDIO_TONE | 关 | 开机提示音 |
| 0x8000 | UIPROBE | 关 | 只读的 UI 普查 |
| 0x10000 | WIFI_SURVEY | 关 | 只调查 |
| 0x20000 | WIFI_STACK | 开 | 官方 Ath12kWifi 栈，独立 SMMU 上下文，SBL |
| 0x40000 | AUDIO_LOOK | 关 | 只读的 look 模式 |
| 0x80000 / 0x100000 | DPU_SCANOUT / DPU_NOFENCE | 关 | DPU 直接 scanout，**从未在真机上跑过** |
| 0x200000 | DPU_PANEL120 | 开 | 面板以 120 Hz autorefresh 运行 |
| 0x400000 | CPU_RETENTION | **关** | 0074。apfs-133-A 显示开启后负载被挤到 cpu0 和 P 核 |
| 0x800000 | THERMAL_LEVEL | 开 | 给 thermalmonitord 提供 mTPL（上限 30） |
| 0x1000000 | AUDIO_SPEAKERS | 开 | 功放出声。清除这一位 = dry 模式，DSP 照常运行但功放不上电 |
| 0x2000000 | CPU_STATIC_FLOOR | 关 | 关闭开关：设置后回到静态下限 11/8，不做触摸 boost |
| 0x4000000 | AUDIO_32 | 开 | 32 位 I2S slot（板子是 48 kHz、2×32 位） |
| 0x8000000 | GPU_LEGACY_TABLE | 关 | 无论编译的是哪个变体，都强制用 legacy GPU 表 |
| 0x10000000 | （麦克风预留） | 关 | |
| 0x20000000 | APPSYNC | 开 | 0075/0076。关掉以后，用 AppSync 装的 App 都打不开 |
| 0x40000000 | WIFI_POLL_1MS | 关 | 关闭开关：恢复 Wi-Fi 空闲时 1 ms 轮询（P7） |
| 0x80000000 | GPU_BW_LOW | 关 | 关闭开关：DDR 投票回退到 index 1（P8） |

常用值：
- `0x25a200af`：用控制台代替 XDCI（0x1 开、0x100 关）。已安装的 App 只要 0x20000000 还在就继续可用。
- `0x5a201ae`：关掉 AppSync。
- `0x52200af`：b10 的配置集（不带 thermal 和 AppSync）。
- 需要回退时，在当前值上 OR 对应的位，例如 `| 0x8000000`。

---

## 4. 测试流程

### 4.1 无人值守循环：`scripts/wuji-cycle.sh <img> <limit> <capture-dir>`

1. 在 Android 下读取 `wuji-log.img` 的旧头部，然后清空 `wuji-log.img` 和 `wuji-con.img` 的第 0 块。用的是 pinfile 的 `rawwriteat`，带旧 sha 校验。
2. `adb reboot bootloader`，确认 `fastboot getvar product` 返回 `Wuji`，然后 `fastboot boot <img>`（**只进 RAM**）。
3. 等待 iPadOS 运行到 `wuji-autoreset` 指定的秒数后自动复位（PSCI SYSTEM_RESET2 warm），回到 Android；最多等 `<limit>` 秒。
4. 等 Android 启动完成后，用 `pinfile rawread` 拉取 `wuji-log.img`（BootLog，SHLOG001 格式）和 `wuji-con.img`（内核控制台镜像），用 `read-sheng-log.py` 和 `wuji-log-read.py` 解码。同时保存 logcat、dmesg 和 bootreason。如果有 diag 导出，也从 `wuji-export.img` 拉取。
5. 退出码：2 = 没有设备；3 = fastboot product 不对；4 = fastboot boot 失败；**5 = 超时没回到 Android**（可能是挂死，也可能是 USB 线被碰动了，比如 apfs-133-B）；6 = 头部没清掉。

**LIMIT 必须设成 `wuji-autoreset` + 约 180 s。** 当前 autoreset=900，所以 LIMIT 用 1080。否则脚本会在 Android 回来之前就停止等待。`build-and-cycle.sh` 的“device did not return”可能是误判，以日志为准。

### 4.2 hands-on 镜像（关掉自动复位）

把 `wuji-autoreset=900` 原地改成 `wuji-autoreset=0  `（长度不变，后面补两个空格）。payload 里只有这一处，没有校验和；`images/apfs-134-appsync/user.img` 就是这样做出来的，`cmp` 只差 3 个字节：

```sh
python3 - images/<label>/boot.img images/<label>/user.img <<'EOF'
import sys
d = open(sys.argv[1], 'rb').read()
old = b'wuji-autoreset=900 '; new = b'wuji-autoreset=0   '   # 600 时用 b'wuji-autoreset=600 '
assert d.count(old) == 1, d.count(old)
open(sys.argv[2], 'wb').write(d.replace(old, new))
EOF
```

hands-on 结束后：**设置 > 关机** 和低电保护都会走 0035 的 warm reset，回到 Android（没有真正的关机）。长按电源键也能回到 Android。

### 4.3 live USB 控制台（只适用于带 `0x1` 的镜像）

`scripts/dev/usbcat.sh [out.txt]` 会等待 `/dev/cu.usbmodem*` 出现，然后持续记录。**stty 和 cat 必须共用同一次 open**，否则 DTR 会把重放的日志吃掉。0x1 和 0x100 互斥，所以开着 AppSync 和配对的镜像没有 live 串口，只能看 UFS 上的 BootLog 加上 Mac 端 `idevicesyslog` 的输出。

### 4.4 读结果

- `captures/<label>/cycle.log`、`cycle.json`：是否回到 Android、用了多少秒、日志是不是本次新写的（`fresh`）。
- `console-wuji.txt`：内核控制台全文，带时间戳。重点看这些行：
  - `wuji-fault: <proc>[pid] pc <image+off> lr … far …` 和后面的调用帧
  - `wuji-exit:`
  - `wuji-autoreset: timeout at 600 s` 表示正常跑满
  - `PANDORA CPU …`：governor 的每次 tick、`THERMAL` 告警
  - `wuji power: bat … | in … mW bat … mW sys … mW`：每 30 s 一行
  - `[PUGPU] table: …`、`[PUGPU] BUSY: 30 s: busy x% … N submissions`、`[PUGPU-TEXT]`
  - `[bluetooth sk] ctl_register … firmware=…`、`[bluetooth-runtime] library=5/0 executables=5/0`
  - `wuji wifi: address published before launchd`
  - `wuji-data: stale BT bundle …`
- `decoded/*/latest.txt`（BootLog 最后一个 slot）和 `slots.txt`（每个 slot 都有，大约每 2 s 一个）：
  - `X0 AKS opens=… calls=…`，以及 `X1 <selector>:<count>`：AKS 各 selector 的调用次数。17 是 `aks_get_device_state`
  - `[stuck] stuck threads now 0`：卡住的线程；hint=22 这类行表示有线程卡住
  - `[idle] cleared/refused/enter=…`
  - `[bluetooth] state=2 … baud=3200000`、`[bluetooth stack] power=2 … connect=1`、`[bluetooth proc] bluetoothd=<pid>/1 BlueTool=…`
  - `[audio] … serve=…ms`、`[audio-service] st=1 …`、`[audio-io] …`、`[amps] …`
  - `[cmdline] len=… wuji-f=…`
  - `[sigp] recovered=…`

**标准通过清单（每次启动都检查）：**
1. 回到 Android，`wuji-autoreset: timeout at ≈600/900 s`；`fresh: true`。
2. `wuji-fault:` 为 0 条（已知例外见 6 节的 SpringBoard ImageIO 问题）；没有 `memlimit`/jetsam 杀掉系统进程。
3. `[stuck] stuck threads now 0`，没有 hint=22 卡住行。
4. `[bluetooth proc] bluetoothd=<pid>/1`，即 bluetoothd 拿到了 transport；`[bluetooth stack] power=2`。
5. `[audio-service] st=1`，audio-serve 有值。设了 0x1000000 时 `[amps]` 显示 0x3，没有 latch。
6. 没有 `THERMAL` pause；`wuji power` 在合理范围内（见第 5 节）。
7. GPU：`[PUGPU] table` 是预期的变体；没有中途 reset（`con-header.json` 里 `final: true`）。

### 4.5 截图、日志导出

`diag=1` 打开 BootDiagExport，导出到 `wuji-export.img`，`wuji-cycle.sh` 会自动解包。这个参数会占用命令行空间，需要时临时加，并去掉一个别的参数。

### 4.6 统一日志的只读拉取（`scripts/logtools/`）

Data 持久化在 `/data/unixnu/wuji-data.img`（8200 MiB）里。store 窗口从文件块 1983 开始：1 块头（`SHNGDATA`）、64 块 bitmap，然后是页数据。拉取过程只用 `pinfile rawreadat` 和 `sha256sum`，**不写任何东西**。

1. 先用 `rawreadat /data/unixnu/wuji-data.img /dev/block/by-name/userdata <(1983+1)*4096> <64*4096>` 拉取 bitmap，保存为 `DIR/bitmap.bin`。头部块在 `1983*4096`，长度 4096。（偏移来自笔记 `amxd-reports.md`：窗口 = 文件 2099200 块减去 1+64+2097152 块；**【未核实】** 本次没有重新执行。）
2. `python3 scripts/logtools/wdpull.py DIR`：按 bitmap 分段拉取页数据，每段对比两端的 sha。
3. `python3 scripts/logtools/wdbuild.py DIR`：把 seed 和拉下来的页合成 `DIR/data.img`。
4. `python3 scripts/logtools/bulkget.py DIR/data.img OUT /db/diagnostics /db/uuidtext …`：用 aston 的 `apfs-read.py` 只读提取文件。
5. `scripts/logtools/logshow-boot.sh OUT/db <boot-uuid 前 8 位> DEC --style ndjson --info --debug > x.ndjson`：用 macOS 自带的 `/usr/bin/log show -D` 解码（`--archive` 不可用）。时间换算：`machTimestamp × 625/12 ns` 就是内核秒数。
6. 统计和检索：`ndjson-agg.py`、`tv3grep.py`、`tv3kw.py`、`tv3time.py`、`tv3count.py`、`tv3dump.py`。

另一种方式：开 0x100 时，在 Mac 上运行 `idevicesyslog > captures/<label>-syslog.txt` 实时抓取（b11b 就是这样拿到 `captures/b11b-syslog.txt` 的）。

---

## 5. 安装 App（AppSync 镜像，wuji-f 含 0x100|0x20000000）

1. 用底部 USB-C 口连接 Mac，平板进入桌面后执行 `idevicepair pair`，在平板上点“信任”（如果弹窗出现），再执行 `idevicepair validate`。`ideviceinfo` 应显示 iPad17,3 / 24A446。
2. `scripts/wuji-install-ipa.sh <app.ipa>`：如果缺少 `application-identifier`，脚本会加上 `WUJI000000.<bundle id>`（installd 仍然要求有这个 entitlement），先给内层代码 ad hoc 签名，再签 App 本身，最后 `ideviceinstaller install`。
3. 测试 App：`tools/wujicheck/`（`build.sh` 生成不签名的 `WujiCheck.ipa`，App 每 5 s 往统一日志写一行 `[WujiCheck] alive …`）。apfs-134 上已经装上并运行过。
4. **限制：** FairPlay 加密的 App Store 应用跑不了，本项目也不做解密。在不含 0x20000000 的启动上，用 AppSync 装的 App 都打不开，加回这一位就恢复。0x100 的镜像没有 USB 串口。

---

## 6. 当前状态矩阵（截至 apfs-136）

| 子系统 | 状态 | 证据 / 说明 |
| --- | --- | --- |
| 启动、SMP、存储 | ✅ 可用 | 8 核 SMP；UFS 根卷，APFS + Cryptex；Data 持久化（`data-persist=2`，apfs-94 之后） |
| 显示 | 🟡 部分 | GOP 加 PANEL120：面板以 120 Hz autorefresh 运行，但 iPadOS 仍然按 60 Hz 合成，因为 `IOMFBDisplayRefresh` 没有发布（refresh-research.md）。亮度调节可用（0059）；panel standby 可用（0x20）。DPU 直接 scanout 没跑过 |
| 触控和按键 | ✅ 可用 | GT9976N，用 WujiTouchCore（移植自 sheng 的 NvtTouchCore，28×44 grid）。电源键和音量键可用；ButtonProbe 对电源键 ≥300 ms 才上报（b10），这样锁屏键能到 SpringBoard |
| Wi-Fi | ✅ 可用（每次重启都要手动连接） | 官方 Ath12kWifi + supplicant。MAC 在 launchd 之前发布，所以 MobileGestalt 的 wifi 能力为 true，设置里能看到 Wi-Fi 行（apfs-131，b10-verify）。en0 大约在 95 s 起来。系统存不住网络密码（limits） |
| 蓝牙 | ✅ 开启 | QCA UART 3.2 Mbaud，bluetoothd 拿到 transport（apfs-129/131），已开电，LE 扫描能收到真实广播。设置里的开关从“关→开”没有测过。RX 是轮询方式，A2DP 吞吐量没有调过 |
| 音频 | 🟡 部分 | ADSP 和 SPF 正常运行；扬声器能播放系统声音（apfs-132 锁屏声：878 个 period，0 丢失）。0073 RT clamp 修复了 CoreAudio IO 线程被拒的问题。音量上限 -6 dB。**麦克风不可用** |
| GPU | 🟡 固定频率 | 固定 500 MHz（`pandora_gpu_perf=9`），legacy 表。ios-hyper 形状的表在 apfs-135 上 165 s 时 reset，正在二分（见第 7 节）。governor 和 step test（0x10）没有启动测过 |
| CPU、温控、电源 | ✅ 可用 | governor 带活动下限加 600 ms 触摸 boost，95 °C 降频，112 °C 暂停。ThermalLevel 服务（0x800000）已应答 thermalmonitord（apfs-133）。低电保护（WujiBattery.cpp，无 wuji-f 位）：拔电、放电、开机 ≥120 s，且（≤3 % 并 <3800 mV 连续 2 次，或 ≤3450 mV 连续 3 次），60 s 宽限后 sync，再走 0035 复位 |
| 功耗 | 📊 | 熄屏待机约 **2.65 W**（apfs-132，按电源键熄屏后的窗口）。亮屏静止约 **4.4–5.1 W**（apfs-133-A 在 186–246 s 为 5.14/4.38/3.74 W；apfs-132 为 4.96/4.99 W）。亮屏且画面不变时 backboardd 仍在持续合成，约 **192 次 submit/s**，GPU 占用 41 %（b11a-anomalies.md） |
| AppSync 和 USB 配对 | ✅ 可用 | apfs-134：配对后识别为 iPad17,3 / 24A446，WujiCheck 安装并运行 |
| 钥匙串和 AKS | ✅ 可用 | 用本机 seed（apfs-130 起）。apfs-133-B 出现过 selector 17 调用风暴（见第 7 节） |
| securityd | ✅ 已修 | 0072 修复了 dyld pager 的 ABBA 死锁。修复前 29 次启动里有 6 次 securityd 挂住，bluetoothd 也会跟着卡在钥匙串上 |
| siriactionsd | ✅ 已重新启用 | 关掉它会让 Camera 控件在 WidgetKit 里 trap（apfs-130：LauncherControlExtension 3 次 fault） |
| 设置 > 关机 | ⚠️ 按设计 | 会复位回 Android，没有真正的关机 |
| 序列号 | ⚠️ 按设计 | 不显示序列号，不伪造身份（gap-identity.md） |
| 睡眠 | ❌ | `sleep-disabled=1`；电源键只控制面板 standby |
| 传感器 | ❌ | 需要 FastRPC/QRTR SEE 和 ADSP 静态域 |
| 相机、蜂窝 | ❌ | 不在当前范围内（gap-cellular.md）。`cameracaptured` 已禁用 |
| Apple ID | ❌ | 只做了调研（gap-account.md） |

---

## 7. 已知问题和待办（按优先级）

1. **GPU 二分。** `images/apfs-136-gpu-{A,B,C}`（变体 1/2/4）**已构建，还没测**。另外要**重跑一次 `apfs-135-gpu1-fixed500`**（kgsl 表，固定 500 MHz，165 s 时 reset），排除偶发 reset 的可能。apfs-135 的 `gpu2-step` 和 `gpu3-gov` 也已构建、未测。下一步：每个镜像跑 `wuji-cycle.sh img 780`，比较 reset 时间和 `[PUGPU] BUSY`。相关材料：`gpu-hyper-impl.md`、`perf-gpu.md`、`ios-hyper-review.md`、`IOS_HYPER_COMPARISON.zh-CN.md`。历史上 ≥578 MHz 跨 NOM 边界都会 reset，见第 8 节。
2. **SpringBoard 在 ImageIO+0x107650 处 fault**（far 0x20，大约在 100 s）。apfs-135 的两次启动都有，**apfs-134（b11b）的 idevicesyslog 里也有**（`captures/b11b-syslog.txt`）；apfs-133 及之前是 0 fault。所以它是从 b11b（AppSync）开始出现的。**假设【未核实】：** 跟 AppSync 换成 owner 签名的 SpringBoard 副本有关。下一步：用 `0x5a201ae`（关掉 AppSync）启动一次做对照；对照 `ImageIO+0x108c2c/0xf4fc0/0xe9de8` 这几帧做符号化。
3. **AKS selector 17 风暴。** apfs-133-B 大约从 90 s 起，在一次不支持的 selector 31 调用之后，出现约 500 次/s 的 `aks_get_device_state`。下一步：在 KeyStoreProbe 里记录调用者的 pid 和进程名（b11a-anomalies.md §2a）。
4. **260 s 合成锁屏后显示屏自己亮了。** 在 264.9 s 出现 `request_power_change powerstate 1`，期间没有按键也没有触摸，之后一直亮屏合成，约 192 submit/s。下一步：找到唤醒来源（b11a-anomalies.md §1a）。
5. **向 iPadOS 发布 120 Hz：** 发布 `IOMFBDisplayRefresh`、TimingElements 和 `IOMFBNumLayers`（refresh-research.md、ios-hyper-review.md 的 C 项）。
6. **零拷贝 DPU scanout：** 参考 ios-hyper `backlight.c` 和 MiniIOMobileFramebuffer 的做法（0x80000 路径，从没跑过）。
7. **传感器：** 走 ADSP FastRPC/QRTR（SEE service 400）。
8. **麦克风**（0x10000000 已预留）。
9. **真正的关机：** 移植 aston 的只读 unmount 补丁，单独一次启动验证。
10. **Core retention（0074）：** 目前关闭。apfs-133-A 里 49 % 的 retention 很短，负载被挤到 cpu0 和 P 核（b11-p6-design.md、b11a-anomalies.md）。
11. **序列号显示（可选）：** 只用这台机器自己的 Lenovo 序列号，只在本地，不伪造 Apple 身份（gap-identity.md）。
12. **蜂窝**（gap-cellular.md）、**Apple ID 调研**（gap-account.md）、**AirDrop**（Ath12kWifi/QcaBluetooth 上游已有 AWDL 工作）。
13. 记录维护：`porting.toml` 里的不少 `limits`/`next_action` 已经过时，比如 audio 那条还写着“ADSP 从未启动”，appsync 那条还写着“Not booted”。需要按本文第 6 节的状态逐条更新。`README.md` 也仍然是旧内容。

---

## 8. 经验和坑

- **4K 内核上的 16K dyld pager：** 一个 16 KiB 的 chained-fixup 页由 4 个 4K 源页拼成。原来的实现拿着一个 busy 源页去 peek 其他部分，两个线程就会 ABBA 死锁，由 0072 修复。securityd 挂住会连带 bluetoothd 卡在钥匙串上。
- **timebase 是 19.2 MHz，不是 24 MHz：** CoreAudio 按 24 MHz 计算，请求 1200000 ticks（50 ms），在这里实际是 62.5 ms，超过了 `max_rt_quantum`，于是被拒绝，audiomxd 一帧也没播。0073 把它 clamp 到上限。凡是写死 tick 数的代码都要注意这一点。
- **Gunyah 和 SMMU：** Gunyah 把 SMR/S2CR/context bank 交给内核自己管，归属只是内核这边的约定。apps-SMMU 的写入方（触控、Wi-Fi、USB、音频、DPU）必须走同一把锁（`AppsSmmuLock.h`，3dd3730）。硬件 IO coherence 在 Gunyah 下不能用（`wuji-gpu-hwcoh=0`）。核间唤醒要用 `armcpu-spi-ipi` + `clearpend` + `wuji-clear-sigp`：自发 SGI 在 Gunyah 下根本不会产生。
- **addon 解包器只写不删：** 它只写入有变化的文件，从不删除。从 addon 里拿掉的文件会一直留在 Data 上，比如 apfs-125 的 BTAudioHALPlugin 副本让 audiomxd 每秒失败约 6000 次，最后被 jetsam 杀掉，后来由 0070 删除。所以带 0062 的镜像必须一直带着同一套 xpc/launchd 层。
- **0068 是 union overlay：** 下层 OS 目录仍然可见，所以 board 不要再带一份系统插件，否则会加载两次（`audio_system_plugins = []`）。
- **MobileGestalt 缓存：** MGCache 在 MobileGestaltHelper 启动时（约 60 s）重建。Wi-Fi MAC 必须在 launchd 之前（约 36 s）发布，否则缓存里的 wifi 能力是 false，设置里就没有 Wi-Fi 行。需要强制重建时用 0058（`wuji-mgcache-reset=1`）。
- **命令行预算：** 992/1000 字节，不能再加参数，新功能一律用 `wuji-f` 位。
- **`__TEXT` 和 `__DATA_CONST` 预算：** native `__TEXT` 已经满了（prelink 会报 `No room`）。新代码的格式字符串要放进 `__DATA_CONST`（用 `WujiLog.h` 的 `WUJI_LOG`），大缓冲区不要做成 static，也不要放在类里。每次改动都要查看段大小的增长（参见 b10-impl.md 的做法）。
- **GPU：** `pudding_gpu=15` 是必需的；设成 14 会跳过 a8xx hw_init 的剩余部分，画面全黑。DCVS 只要跨过 NOM 边界（≤500 ↔ ≥578 MHz）就会在 7–50 s 后硬复位（apfs-71..88）；578–1200 MHz 的 DCVS 也会 reset。固定 500 MHz 跑满过 1800 s（apfs-93）。`swaptest=1` 会让 backboardd 在约 20 s 后被看门狗杀掉，只能用来做一次性检查。GPU 的沙盒授权必须是 `"*"`，否则 widget 拿不到 Vulkan 设备。
- **静默 reset 的特征：** 往往在某个 GPU 客户端关闭或退出后几秒内发生。30 s 看门狗触发等于整机挂死。
- **`data-reset=1` 每次启动都会清空 Data。** migration 只在之后去掉 data-reset 的那些启动里才会保留下来。
- **UFS 报告为“Virtual Interface”时：** Data 卷会被标记为 MNT_REMOVABLE，CoreFoundation 就不再 mmap 资源，widget 会因为 42 MB 的 loctable 被 memlimit 杀掉。现在发布为“Apple Fabric”（ShengUfs 补丁）。
- **控制台交接只用 0054 的标志，不用 gc_pause 或 kPEDisableScreen：** 那两个会停掉 console_write 和日志镜像，看起来就像挂死了。
- **`while pgrep -f PATTERN` 等待循环会匹配到自己的 shell，永远不会退出。** 要等后台任务，用任务通知。
- **TB324ZC 的 ABL 会丢掉 v4 header 的 ramdisk**，所以只能用 header v0。
- **一次启动测多个功能：** 每个启动周期至少 10 分钟，能合并测试的功能就放在一起测。只有共享未加锁硬件的功能，或者最近挂过的功能，才分开测。

---

## 9. 启动历史（apfs-124 … apfs-136）

| 标签 | 镜像和提交 | 改动 | 结果 |
| --- | --- | --- | --- |
| apfs-124-b7 | 116f4cb | Wi-Fi DMA arena 提前到 36 s 预留 | en0 在 95.6 s 起来（之前是 128.6 s），0 fault |
| apfs-125-audsvc | 4418efa 之前 | 官方 ShengAudioService + HAL（0068） | audiomxd 因为重复的 BTAudioHALPlugin 卡在 error 37 循环，内存涨到 75 MB 被 jetsam 杀掉 |
| apfs-126-nobt | 同上 | addon 里去掉了 BT 插件副本 | 问题照旧：解包器不删文件，Data 上的旧副本还在。由此写了 0070 |
| apfs-127-stale（以及 -user） | 同上 | 0070 删除残留的 bundle | `wuji-data: stale BT bundle … removal 0`，0 fault |
| apfs-128-early | — | **【未核实】** 只有镜像，没有 capture。可能是音频服务提前发布（约 52 s）的那一版 | — |
| apfs-129-combined | 4418efa | 音频、设置里的 Wi-Fi 行、BT 栈、perf B1 合在一起 | bluetoothd 拿到 transport，0 fault |
| seed-reset-1 | 4418efa | 本机 seed 的一次性 Data reset | 完成 |
| apfs-130-seed | 4418efa | 本机 seed 首次正常启动 | 3 个 fault（LauncherControlExtension，因为 siriactionsd 被禁用）；securityd 挂住，bluetoothd 卡在钥匙串上 |
| apfs-131-vmwait | 768665c | 0072 dyld pager 修复，重新启用 siriactionsd | 0 个卡住行，bluetoothd 拿到 transport，0 fault，空闲 CPU 1–6 %，约 3.69 W |
| apfs-132-b10（以及 -user） | 02b6013 | 扬声器出系统声、0073、Wi-Fi 轮询退避、GPU 带宽下限 | 锁屏声从扬声器播出；0 fault；熄屏约 2.65 W |
| apfs-133-b11a-A / B | c7fa0a4 | A：0x5e200af（retention + thermal）；B：0x5a200af | 两次都是 0 fault，thermal 服务有应答。A 的 retention 把负载挤到 cpu0，因此默认关闭。B 显示“没回来”是因为 USB 线被碰动了。B 出现 AKS selector 17 风暴 |
| apfs-134-appsync（以及 user.img） | d3e8e8c（b11b） | USB 配对 + AppSync，0x25a201ae，autoreset 900 | hands-on：配对成功，WujiCheck 安装并运行。idevicesyslog 里有 SpringBoard ImageIO fault |
| apfs-135-gpu0-legacy | 9cf57b0 + 未提交的 gpu-hyper 改动（kernel 为变体 7），四个 135 镜像只有 wuji-f 不同 | 用 wuji-f `0x2da201ae` 强制 legacy | 跑满 600 s；SpringBoard ImageIO fault 1 次（100 s） |
| apfs-135-gpu1-fixed500 | 同上 | kgsl 表（变体 7），固定 500 MHz | **大约 165 s 时 reset**（控制台 `final:false`）；ImageIO fault（101 s） |
| apfs-135-gpu2-step / gpu3-gov | 同上 | step test 和 governor | 已构建，**没测** |
| apfs-136-gpu-A / B / C | d65fae6，分别为变体 1 / 2 / 4 | 二分 ACV 阈值、GMU 两档、15 档 GX 表 | 已构建，**没测**（sha256 见 `gpu-bisect.log`：A `456547f0…`、B `a8ca2398…`、C `546b8d2a…`） |

更早的历史（apfs-1 … apfs-123）见 `git log` 和 `porting.toml` 各 area 的 findings。`images/ram16-lab/` 和 `captures/ram8-legacy-1` 是另一个会话正在做的内存实验，**【未核实】**，不在本文档范围内。

---

## 10. 从零重建 addon（`gpuaddon.bin` + `owner-trust.bundle`）

addon 里有 Apple 二进制和专有固件，**绝对不能提交**。当前用的版本是 `~/code/unixnu/addons/addon14/`（从临时目录复制出来的，136 MB；`gpuaddon.bin` sha256 `913cbd23…`，`owner-trust.bundle` sha256 `642a1dc2…`）。每一步都把输入目录 `IN` 复制成新的输出目录 `OUT`（OUT 不能和 IN 相同），中间产物放在 `OUT/work`。每个 stage 脚本写入前都会做和 DarwinBoot 一样的检查：NGPUADD2 头、64 MiB 上限、trust 模块能解析、`codesign --verify --strict`。

```sh
U=~/code/unixnu/UniXNU; W=~/code/unixnu/wuji-align; A=~/code/unixnu/addons; OS=~/code/unixnu/ipsw-24A446/fs/043-68950-668.dmg
# 0) 基础 GPU addon（Adreno Metal 插件）。步骤与 UniXNU build-boot-runtime.py 的 build_plugin() 和 make-gpu-addon 调用一致。
#    【未核实】当初 addon2 用的确切参数没有记录下来。
cd $U && python3 scripts/build-adreno-metal-bridge.py --target ios27 --manifest-only \
      && python3 scripts/build-turnip-darwin.py --target ios27 \
      && python3 scripts/build-adreno-metal-plugin.py --target ios27 --no-replay --reuse-bridge     # 输出 build/adreno-metal-plugin27
#    （mesa 检出、打补丁和 venv 的准备见 build-boot-runtime.py 第 102-121 行）
mkdir -p $A/a0 && ADRENO_PLUGIN_DIR=$U/build/adreno-metal-plugin27 python3 scripts/make-gpu-addon.py --publish --no-daemon $A/a0/gpuaddon.bin
python3 scripts/bundle-ipsw-trust.py $A/a0/apple-trust.bundle out/ipsw/24A446/043-68950-668.dmg.aea.trustcache out/ipsw/24A446/043-69086-713.dmg.aea.trustcache
python3 scripts/trust-append-module.py $A/a0/apple-trust.bundle $A/a0/owner-trust.bundle <插件和 adrenoprobed 的 CDHash…>
# 1) Wi-Fi 和音频固件（只来自设备本身，按 manifest 校验）
cd $W && python3 scripts/stage-wifi-firmware.py $A/fw && python3 scripts/stage-audio-firmware.py $A/fw
mkdir -p $A/a1 && python3 $U/scripts/addon-add-dir.py $A/a0/gpuaddon.bin $A/a1/gpuaddon.bin firmware $A/fw/firmware && cp $A/a0/owner-trust.bundle $A/a1/
#    （stage-audio-firmware.py 的说明里推荐的就是这种 addon-add-dir 用法；Wi-Fi 的前缀 firmware/qcom/peach 也在 firmware/ 下面）
# 2) 运行时层，顺序很重要
python3 scripts/stage-wifi-runtime.py       $A/a1 $A/a2 --os-image $OS     # supplicant、合并后的 launchd cache（0062）
python3 scripts/stage-audio-runtime.py      $A/a2 $A/a3 --os-image $OS     # ShengAudio.driver（0068）；不带系统插件
QCA_BLUETOOTH_DIR=~/code/unixnu/refs/QcaBluetooth \
python3 scripts/stage-bluetooth-runtime.py  $A/a3 $A/a4 --os-image $OS     # 打过补丁的 bluetoothd、BlueTool、QcaBTType0、Peach BT 固件（0071）
python3 scripts/stage-launchd-environment.py $A/a4 $A/a5 --os-image $OS    # 把 BlueTool 的 job overrides 合并进唯一一份已签名的 launchd.plist
python3 scripts/stage-appsync-runtime.py    $A/a5 $A/addon15 --os-image $OS # AppSync（0075/0076）：installd、backboardd、helper、SpringBoard 副本
```

每一步都会在 OUT 里留下 `*.json` 报告。拿 `addon14/*.json` 对照新生成的报告，可以确认 CDHash 和文件数是否一致。验收标准：在新 addon 上跑完整构建并启动一次，按 4.4 的清单检查。

---

## 11. 附：本次交接做的整理

- 构建和测试脚本从 `/private/tmp/...` 迁入 `scripts/build/`，路径全部改为变量。另外新增 `scripts/dev/`（cc1.py、usbcat.sh）、`scripts/logtools/`（统一日志工具）和 `tools/wujicheck/`（测试 App 的源码）。`scripts/wuji-seed.sh` 的 `WUJI_PACKAGE` 默认改为 `scripts/build/package27.sh`。
- 笔记脱敏后复制到 `docs/notes/`：删除了 MAC/BD 地址，`/Users/<user>` 换成 `~`，人名换成 the owner。脚本扫描确认 seed、SoC 序列号和 adb 序列号的出现次数都是 0。`gap-identity.md` 里的 `00008142-0000000000000001` 是示例 seed 0x1 对应的 UDID，不是本机的。
- addon14 已复制到 `~/code/unixnu/addons/addon14`（在 git 之外）。
