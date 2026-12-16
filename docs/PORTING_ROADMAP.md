# wuji（TB324ZC，SM8850）iPadOS 27.0.1 移植路线图

**更新：** 2026-12-17（`align/official` @ `d65fae6`）。状态和证据见 [HANDOFF.md](HANDOFF.md) 第 6–9 节，硬件和逐区记录见 [`porting.toml`](../porting.toml)，设计笔记见 [`notes/`](notes/)。所有测试只用 RAM 启动（`fastboot boot`），从不刷写分区。

## 已完成（真机验证）

| 阶段 | 关键提交 | 证据启动 |
| --- | --- | --- |
| UEFI 和 DarwinBoot，进入 XNU，8 核 SMP，UFS 根卷，APFS 加 Cryptex | 0001–0013、0040–0043 | apfs-14/15 |
| 官方存储和 Data 持久化（RamBlock seed + pinned `wuji-data.img`） | 0036、0050、`data-persist=2` | apfs-94/95 |
| SpringBoard 桌面、触控（WujiTouchCore）、按键、亮度、电池 | a27fe62、c8a814c、00c61c1 | apfs-71…98 |
| GPU 合成（Turnip + Adreno Metal，`pudding_gpu=15`，固定 500 MHz） | ad49ddd、79950e1 | apfs-71、apfs-93（1800 s） |
| USB 设备模式和配对，live USB 串口 | 50e31bf、d09fea6 | apfs-104 |
| Wi-Fi（官方 Ath12kWifi，设置里有 Wi-Fi 行），蓝牙（QCA UART，bluetoothd 在线） | e5db09a、4418efa | apfs-129/131 |
| 音频：ADSP、功放，扬声器播放系统声音 | e2c95fe、02b6013（0073） | apfs-132 |
| 性能和功耗 B1：governor、触摸 boost、温控、ThermalLevel 服务、低电保护 | 4418efa、c7fa0a4 | apfs-131/133 |
| securityd 和 dyld pager 死锁修复（0072） | 768665c | apfs-131 |
| AppSync 和 USB 安装 IPA | d3e8e8c | apfs-134 |

## 下一步（按优先级）

1. **GPU 频率表二分：** 启动 `images/apfs-136-gpu-{A,B,C}`，并重跑 `apfs-135-gpu1-fixed500`。找出引起 165 s reset 的那一部分，然后测 governor 和 step test（`wuji-f 0x10`）。目标是在不 reset 的前提下超过 500 MHz，或者在低负载时降频省电。
2. **SpringBoard ImageIO fault：** 从 b11b 开始出现。用关掉 AppSync 的镜像（`0x5a201ae`）做对照，再对调用帧做符号化。
3. **亮屏空闲功耗：** 显示屏在 260 s 后自己亮起，原因待查；backboardd 在画面不变时仍有约 192 次 submit/s。另外要查 AKS selector 17 风暴的调用者。
4. **让 iPadOS 知道是 120 Hz：** 发布 `IOMFBDisplayRefresh`、TimingElements 和 `IOMFBNumLayers`（refresh-research.md）。之后做零拷贝 DPU scanout（`wuji-f 0x80000`，参考 ios-hyper 的做法）。
5. **传感器：** 在 ADSP 上走 QRTR/FastRPC（SEE service 400）。**麦克风**（`0x10000000` 已预留）。
6. **电源：** 真正的关机（aston 只读 unmount），平台睡眠（`sleep-disabled=1` 需要改掉），core retention（0074，目前关闭）再评估。
7. **身份和联网：** 序列号显示（可选，只用本机的 Lenovo 序列号）、AirDrop/AWDL（上游已有相关工作）、蜂窝（gap-cellular.md）、Apple ID 调研（gap-account.md）。任何情况下都不伪造真实的 Apple 设备身份。
8. **工程整理：** 把 `fix-wuji-prelink.py` 并入 XnuPrelink；整理 `wuji-f`（字已满，回收调试位或者开第二个字）；更新 `porting.toml` 里过时的 limits；改用 board 的 `payload.runtime` 来代替手工 stage 出来的 addon。

## 不做或暂缓

- 6 GiB 内存窗口扩展（机主已决定暂缓）。
- USB 网络共享（NCM）：只做 Wi-Fi。
- 解密或运行 FairPlay（App Store）应用。
