# Lenovo Legion Y700 AI Infinite 5G (`TB324ZC` / `wuji`) — UniXNU iPadOS 27.0.1 移植交接文档

**更新时间**：2026-12-14  
**目标设备**：Lenovo Legion Y700 AI Infinite 5G（型号 `TB324ZC`，代号 `wuji`，序列号 `HA2P00Z8`）  
**硬件平台**：Qualcomm SM8850-AC（Kaanapali / Canoe，8 核 Oryon 6P + 2Prime，16 GB RAM，8.4" Tianma `RM693A0` `1600×2560` OLED DSC CMD，Adreno 840v2 `0x44050a01`，Goodix `gt9976n_thp` SPI 触控）  
**目标系统**：Apple iPadOS 27.0.1（`24A446`, `arm64e`, `xnu-12377.121.6`, `iPad17,3` / `J820AP`）  
**核心约束**：
- **零清数据双系统**：不动 Android 与任何分区数据，所有 iPadOS 根镜像存放在 F2FS pinned 文件 `/data/unixnu/ipados27-root.img`（`126` extents on `/dev/block/sda14`）。
- **只做 RAM-only 启动测试**：严禁刷写 `boot` / `userdata` 等任何持久分区，始终只用 `adb reboot bootloader` + `fastboot boot <boot.img>`。

---

## 一、仓库、分支与本地关键路径

### 1. Git 仓库与最新提交
| 仓库 | 远端 / 分支 | 本地 WSL 路径 | 当前 `HEAD` | 说明 |
| --- | --- | --- | --- | --- |
| **UniXNU-wuji** | `git@github.com:ixame/wuji.git` (`main`, Public) | `~/unixnu-wuji/UniXNU-wuji` | `cb97792` | Format 2 设备仓库（`board.toml`, `feeds.toml`, XNU 补丁 `0001`–`0011`, CI `package.yml`, `fix-wuji-prelink.py`） |
| **uefi-wuji** | `git@github.com:ixame/uefi-wuji.git` (`main`) & `ixame/wuji` (`uefi-wuji` 分支) | `~/unixnu-wuji/uefi-wuji` | `acca938` | Mu-Silicium UEFI（`0xE0000000` 低位窗口 + `0x8C0000000` 5 GiB 高位 RAM + `1600×2560` GOP `0xFC800000`） |
| **UniXNU** | `UniXNU/UniXNU` | `~/unixnu-wuji/UniXNU` | `46e7331` | 官方主仓库 |
| **参考仓库** | `UniXNU-sheng` / `UniXNU-pudding` / `data-a-live` | `~/unixnu-wuji/{UniXNU-sheng,UniXNU-pudding,data-a-live}` | — | `sheng` 为 iPadOS 27 参考；`pudding` & `data-a-live` 为 SM8850 (小米 17 / Canoe) 参考 |

### 2. 已提取固件与本地产物
- **设备实机提取资产**（`~/unixnu-wuji/stock/`）：
  - `live-wuji.dtb`（894 KB，实机提取完整 DTB）
  - `wuji-root-extents.json`（`/data/unixnu/ipados27-root.img` 的 126 条 FIEMAP extent）
  - `wuji-ipados27-trustcache.bundle`（87 KB，`StaticTrustCache` 3547 项 + `Cryptex1,SystemTrustCache` 130 项）
  - `gpu_fw/`：`gen80200_sqe.fw` (119K)、`gen80200_gmu.bin` (110K)、`gen80200_aqe.fw` (26K)、`gen80200_zap.mbn` (12K)、`goodix_config.cfgb` (56K)
- **最新已下载并刚 RAM 启动的镜像**：
  - `C:\Users\home-pc\.gemini\antigravity\scratch\unixnu-wuji\ipados27\wuji-ipados27-cpu-desktop-boot.img`（来自 CI Run `49304638752` / 提交 `cb97792`，已通过 `fastboot boot` 启动，**尚未拍照回看最终屏幕结果**）
- **ADB / Fastboot 工具**：`C:\Users\home-pc\Downloads\super命令行\bin\{adb,fastboot}.exe`

---

## 二、已完成并实机验证的里程碑

| 阶段 | 状态 | 实机验证证据 / 关键细节 |
| --- | --- | --- |
| **1. UEFI + DarwinBoot + 4.75 GiB 高位内存** | ✅ 实机通过 | `uefi-wuji` (`acca938`) 移至 `0xE0000000` 避开 TZ XPU，暴露 `0x8C0000000` 5 GiB 窗口；XNU 托管 `pages=0x1256a1`（~4.58 GiB）；原生 `kPETextScreen` 控制台清晰显示 |
| **2. 8 核 Oryon SMP + 虚拟定时器** | ✅ 实机通过 | `0003-wuji-smp-oryon-aff2.patch` + `0004-wuji-kernel-stack-shift.patch` + `0005-wuji-virtual-timer-only.patch`，8 核全部上线 |
| **3. SM8850 UFS 4.0 Pinned 零清数据根卷 + APFS** | ✅ 实机通过 | `0006-wuji-sm8850-ufs-root.patch` + `0007-wuji-bsd-apfs.patch`：`wujiufs0` (9168 MiB `SHNGROOT`) 挂载 `Rave24A446.J817J818J820J821OS`（223,361 文件）零错误 |
| **4. Cryptex1,SystemOS + `dyld_shared_cache` + TrustCache** | ✅ 实机通过 | 挂载 4 MiB `tmpfs` 至 `/private/preboot` 并挂载 `/dev/wujiufs1` 至 `/private/preboot/Cryptexes/OS`，使原生软链 `/System/Cryptexes/OS` 生效：`dyld_cache rc=0`；官方 TrustCache 打包进 payload |
| **5. `GopFramebuffer` 显示 + `AppleKeyStoreState`** | ✅ 实机通过 | `IOMobileFramebufferLegacy::start` 成功，默认 `IOSurface` 就绪：`1600x2560 stride 6400 bytes 16384000`；`aks=1 aks-sls=3` 就绪 |
| **6. `/private/var` 可写镜像 + Swap ON + `/sbin/launchd`** | ✅ 实机通过 | `0009-wuji-var-tmpfs.patch` 改为非递归堆队列 BFS，实机镜像 `dirs=118 files=59 links=11 bytes=668198`（解决递归爆 16 KiB 内核栈问题），Swap ON，无 panic 进入 `/sbin/launchd` |
| **7. iPadOS 27 (Darwin 26) ABI 完整补丁** | ✅ 已合入编译 | `0010-wuji-ipados27-abi.patch`：`psa_from_darwin26`、`security.mac.lockdown_mode_state_public`、4K 内核 16K `dyld_pager`、`IOUserClient2022` 探测兼容、`owner-dataprotect=1`、`hw.pagesize` 沙盒豁免、关键进程退出日志 (`wuji-exit:`) |
| **8. 跳过 `libignition` + `disabled.plist` + SM8850 CPUFreq** | 🟡 已编出并启动、待看屏幕反馈 | 提交 `cb97792`（Run `49304638752`）已合入：`commpage_update_dyld_flags(dyld_flags \| 8)`、`disabled.plist` + `disabled.migrated`（禁用 `com.apple.watchdogd` + `lite=1` 后台服务）、完整 5 份 skip-setup plist，以及 `0011-wuji-sm8850-cpufreq.patch`（SM8850 6P+2Prime SCMI PDP 调频，DTB `pdp-sram@81f08000` 已核对一致）。**已实机验证跳过 `libignition`（`IMG_1843.HEIC`），精确停在 `dyld` 找不到 shared cache（见下方最新实机结果补充）。** |
| **9. CI 自动化与提速（24 分钟 → 12 分钟）** | ✅ 已落地 | ① 仓库公开以使用免费 macOS runner；② `scripts/fix-wuji-prelink.py` 自动修补 `sandbox` (`_thread_tid`, 1 槽) + `tmpfs` (`vnop_*_desc`, 11 槽) 并重打包 `boot.img`；③ `scripts/build-wuji-fileset-ref.py` 复用缓存的 `RELEASE` 参考核（砍掉 10 分钟重编）；④ `uefi-wuji` 改为浅克隆按需初始化子模块（砍掉 3 分钟） |

---

## 三、补丁清单（`UniXNU-wuji/patches/xnu-12377/series`）

1. `arm64-sleep-hook.patch` — ARM64 休眠钩子
2. `0001-wuji-fbcon-console.patch` — 原生 GOP 帧缓冲控制台
3. `0002-wuji-dt-interrupt-null-guards.patch` — 设备树中断空指针防护
4. `0003-wuji-smp-oryon-aff2.patch` — SM8850 Oryon Aff2 8 核 SMP 启动
5. `0004-wuji-kernel-stack-shift.patch` — 内核栈偏移适配
6. `0005-wuji-virtual-timer-only.patch` — ARM 虚拟定时器模式
7. `0006-wuji-sm8850-ufs-root.patch` — SM8850 UFS 4.0 驱动 + 126 extents pinned `SHNGROOT`
8. `0007-wuji-bsd-apfs.patch` — 内置只读 BSD APFS（用于挂载 `wujiufs0`/`wujiufs1`）
9. `0008-wuji-mount-cryptex.patch` — `SystemCryptex` 挂载钩子
10. `0009-wuji-var-tmpfs.patch` — 非递归 BFS `/private/var` 镜像 + `/private/preboot/Cryptexes/OS` + `skip-setup` 5 份 plist + `disabled.plist` & `disabled.migrated` + `commpage_update_dyld_flags(dyld_flags | 8)`
11. `0010-wuji-ipados27-abi.patch` — Darwin 26 / iPadOS 27 ABI 兼容层（来自 `UniXNU-sheng`）
12. `0011-wuji-sm8850-cpufreq.patch` — SM8850 8 核 Oryon 双集群 SCMI PDP CPUFreq 调频与温控（`bsd/dev/wuji_cpu.c` + `osfmk/arm/wuji_cpu_idle.c`，`pandora_cpu=2`）

---

## 四、踩坑经验与环境备忘（接手必看）

1. **双 USB-C 口差异**：Y700 仅**底部主 USB-C 口**能被 Qualcomm ABL Fastboot 识别；侧边 USB-C 口只能在 Android ADB 下通信，进 Fastboot 会掉线。
2. **下载 CI 产物提速**：本地代理 `http://127.0.0.1:7890` 用于 `api.github.com`（加 `curl --retry 3 --retry-all-errors`）；但下载重定向后的 Azure Blob (`*.blob.core.windows.net`) 时代理会限速到 ~24 KB/s 并报 TLS EOF，必须用 **`--noproxy '*'`** + 16 线程 × 1 MiB Range 分片直连下载（56 MiB 约 1.5～4 分钟）。
3. **8 秒本地快速重打包（免等 CI）**：只改 `boot-args`、TrustCache 或二进制补丁槽时，直接在 WSL 跑 `UNIXNU_UNIQUE_CHIP_ID=0x1 python3 ~/unixnu-wuji/UniXNU/unixnu payload ...` 并将生成的 128 MiB `payload.img` splice 进 `boot.img` ramdisk 槽即可。
4. **已知偏离官方 UniXNU 的架构点（重要）**：
   - 官方 `UniXNU-sheng` / `UniXNU-pudding` 使用苹果预链接的 **`com.apple.filesystems.apfs`** + **`RamBlock` (`Payloads/scratch-data.img`, 3 GiB 稀疏 `DBRDISK1` APFS Data 种子，依然零清数据)** 挂载 `/private/var`。
   - 当前 `wuji` 为快速推进先用了只读 BSD APFS + `tmpfs /private/var`。如果 `cb97792` 跳过 `libignition` 后 `SpringBoard` / `ContainerManager` / `MobileInstallation` 报 `tmpfs` 不兼容，**直接切回官方 `com.apple.filesystems.apfs`（在 `fix-wuji-prelink.py` 中补齐其 4 个 `vnop_*_desc` 槽）+ `RamBlock` + `make-data-seed.py` / `seed-data-skip-setup.py`** 是最稳的官方正解。

---

## 五、下一步行动路线（按优先级排序）

### Step 1（立即）：确认 `cb97792` 实机启动结果
- 检查当前已 RAM 启动的 `C:\Users\home-pc\.gemini\antigravity\scratch\unixnu-wuji\ipados27\wuji-ipados27-cpu-desktop-boot.img` 屏幕画面：
  - 确认是否打印 `wuji_var: set dyld_flags=0x8 (skip libignition)` 且**不再出现 `Darwin Ignition Sequence`**；
  - 确认 `PANDORA CPU` 8 核 Oryon 双集群调频日志是否正常上报（Domain 0: 0–5 核 384 MHz–3.63 GHz；Domain 1: 6–7 核 768 MHz–4.61 GHz）；
  - 确认是否切入 iPadOS 27 图形桌面（`SpringBoard`），或查看 `wuji-exit:` 打印的退出码/原因。

### Step 2：若 `tmpfs /private/var` 阻挡 `SpringBoard`，切换至官方 `RamBlock` + 读写 APFS Data 种子
- 扩展 `scripts/fix-wuji-prelink.py` 修复 `com.apple.filesystems.apfs` 的 4 个 `vnop_*_desc` 重绑定槽，恢复官方 `com.apple.filesystems.apfs` 并移除 `0007-wuji-bsd-apfs.patch` / `0009` 的 `tmpfs` 路径；
- 在 CI 的 macOS 环境用官方 `scripts/make-data-seed.py` + `scripts/seed-data-skip-setup.py --no-auto-dim --build=24A446` 生成并缓存 `scratch-data.dbr`（纯 RAM 零清数据）；
- 启用 `CONFIG_XNU_NATIVE_RAM_BLOCK=y` 与 `CONFIG_XNU_OWNER_*` 官方完整启动链。

### Step 3：触控与物理按键（可交互桌面）
- 移植 **Goodix `gt9976n_thp` SPI 触控**：DTB 已核对 `reset-gpio = 7`、`irq-gpio = 158 (0x9e)`、坐标范围 `16000×25600`，固件已提取至 `~/unixnu-wuji/stock/gpu_fw/goodix_config.cfgb`；参考 `data-a-live/wsl/pandora_touch.c` 和 `UniXNU-sheng/scripts/hid-device-24A446.json` 接入 `IOHIDFamily`。
- 移植电源/音量键（`pmk8850` PON + TLMM GPIO 101，参考 `UniXNU-pudding/scripts/pudding_keys.c`）。

### Step 4：Adreno 840v2 (`0x44050a01`) GPU + GMU + Metal 硬件加速
- DTB 与固件全部就绪：`qcom,kgsl-3d0@3d00000`、`qcom,chipid = 0x44050a01`、UBWC mode `6`、`kgsl_3d0_irq = SPI 300`、`cx_host_irq = SPI 80`、`qcom,actlr = 0x32b`，以及 4 个 `gen80200_{sqe.fw,gmu.bin,aqe.fw,zap.mbn}` 固件；
- 参考 `data-a-live/wsl/pandora_gpu.c`、`PandoraAdrenoGpu.cpp`、`adreno/ArmSmmu4K*.c`、`docs/GPU_PORT_MAP.md` 与 `UniXNU-sheng` 的 `AdrenoMetal` / `build-boot-runtime.py` 接入 GPUCC / GMU / SMMU / `AGXAccelerator` 与 `fb-gpu=1`。

### Step 5（可选提速 & 安全收尾）
- **本机 20 核编译**：本机 WSL 有 20 核 / 14 GiB 可用内存 / 904 GiB 空闲空间，可从 CI 导出一次 `iPhoneOS SDK` 后启用 `UniXNU/scripts/linux/setup-toolchain.py`，将增量编核时间压至 30～60 秒。
- **安全清理**：交接或迭代结束后，请立即在 GitHub 后台**吊销/轮换**本次对话中临时提供的 Fine-grained PAT，并根据需要将 `ixame/wuji` 仓库权限按需调整。
---

## 六、最新实机结果补充（`cb97792` / `IMG_1843.HEIC`，2026-12-14 22:58）

- **`commpage_update_dyld_flags(dyld_flags | 8)` 实机生效**：彻底跳过了 `libignition`，`dyld` 直接进入 `/sbin/launchd` 动态链接阶段。
- **精确报错**：
  ```
  initproc failed to start -- exit reason namespace 6 subcode 0x1 description: Library not loaded: /usr/lib/libSystem.B.dylib
  Referenced from: <CA54230D-4005-3131-8DC3-CCB7E7EF18E6> /sbin/launchd
  Reason: tried: '/usr/lib/libSystem.B.dylib' (no such file, no dyld cache)
  ```
- **明确根因**：跳过 `libignition` 后，`dyld` 默认只查 `/` 下的 `/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e`，不会自动查 `/System/Cryptexes/OS/...`。按官方 `UniXNU/patches/xnu-12377/offline-owner-systemos-mount.patch`，只需二选一（推荐 ①）：
  1. **官方标准方案**：将 `/dev/wujiufs1` (`SystemOS`) 以 `MNT_RDONLY | MNT_UNION` 联合挂载到 `/`，使 `/System/Library/Caches/com.apple.dyld/` 与 `/usr/lib/` 直接叠在根目录下；
  2. **环境变量方案**：在 `load_init_program_at_path` 的 `envp` 传入 `DYLD_SHARED_CACHE_DIR=/private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld`（以及 `DYLD_FALLBACK_LIBRARY_PATH=/private/preboot/Cryptexes/OS/usr/lib`）。
- **额外观察**：本轮 panic 时显示 `pages=0x12566a free=0x000000000000091d`（此前 `IMG_1839` 为 `free=0x122ead`），下一轮同步排查空闲页骤降原因。
