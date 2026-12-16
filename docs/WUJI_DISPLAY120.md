# Wuji 120 Hz 显示实验

2026-12-17，TB324ZC 16 GB，iPadOS 27.0.1 24A446。设备仓库基线 9b25f83，UEFI 3975a26，UniXNU c425162，GopFramebuffer f39d82b。保留 12 GiB XNU 内存和固定 500 MHz GPU。实验通过 fastboot boot 临时加载，镜像含本机数据，不分发。

## 启动和显示路径

- 将显示调查移到特性线程启动后的第一个空档。保留 INTF1 传输计数器前后测量，切换失败恢复旧值。保持音频、Wi-Fi、蓝牙原有错峰顺序。延后接管显示 SMMU，避开触控和 Wi-Fi 初始化。
- wuji-f 的 0x80000 选择直接显示，0x100000 保持关闭以等待 GPU fence。要求本板双 VIG、同尺寸 BGRX 和已知 MDSS 路由。受支持的画面通过 SMMU 映射，等待 CTL 提交完成并检查两条管线的当前地址。记录失败和回退。
- wdma=1 为显示域单独分配并固定一个命令页。先发送 DCS NOP，控制器确认完成后，亮度调节可走 DSI0 内存 DMA。保留 FIFO 供休眠和唤醒使用。没有向面板发送其他机型的时序命令。
- 注册时检查刷新间隔，另取 IORegistry 属性。GopFramebuffer 的 publishDisplayAttributes 调用位于 NATIVE_LEGACY_MACOS 条件下，包含桌面显示容器和衍生时序。未将该分支移入 iPadOS。

## 统计口径

只计两条显示管线均确认的直出画面。以单调时钟记录相邻确认时间差，每累计约一秒有效间隔或 128 个样本输出一个窗口。间隔超过 100 ms 单独计数，不参与活动帧率和分位数，因此活动帧率会排除静止和长卡顿。p50、p95、p99、max 单位为微秒。按间隔总数除以有效总时长计算跨窗口帧率，尾部未满窗口不计。

repeat 表示两次确认之间额外的硬件传输，late 表示交付给直出线程后，超过一次传输才确认的额外次数。两者可能重叠，不能相加。unknown 表示计数器无增量或跨度异常。这些计数能反映刷新机会，无法单独归因于某个应用丢帧。GPU 提交数和面板传输频率均不代替直出帧率。

从设备仓库运行离线检查。

```sh
clang++ -std=c++17 -Wall -Wextra -Werror package/tests/wuji_frame_stats.cpp -o /tmp/wuji-frame-stats
/tmp/wuji-frame-stats
python3 scripts/wuji-frame-report.py ../captures/wuji-display120-1
```

## 闪烁与撕裂排查

两次均从 Android 临时启动，先检查内存布局、UEFI、GPU 固定档及 240 秒回退计时。看到桌面后，在设备上读取显示属性，结束时主动重启回 Android。日志目录为工作区下的 captures/wuji-display120-1 和 captures/wuji-display120-2。

第一轮默认 early-retire=1。实际看到闪烁、撕裂，验收失败。第 3,072 次翻帧的诊断显示零锁存超时、零 SMMU 故障、零 GPU 等待超时，同时有两次因 prepare 后未收到新帧而切回面板缓冲区。此计数与工作线程回退不同。保持内存页映射只能保证硬件仍可寻址，无法阻止合成器重新写入显存。

第二轮沿用同一内核，只改 FAT 内的启动参数。加入 early-retire=0，去掉 log-sys=1 和 log-audio=1 以适配参数长度。GopFramebuffer 的 NativeLegacyDisplay.cpp 在 native_legacy_gpu_offer 成功后默认立即调用 retireSwap。关闭该行为后，正常直出路径在 GPU fence 就绪、CTL 提交和两个 VIG 当前地址确认后才经 native_legacy_gpu_complete 完成交换。锁存地址并不保证整帧传输结束，仍需覆盖长时间滑动、亮度变化和锁屏唤醒。

| 指标 | 第一轮 | 第二轮 |
|---|---:|---:|
| 现场观察 | 闪烁、撕裂 | 观察期间未见异常 |
| INTF1 切换时间，内核秒 | 49.117 | 49.103 |
| 切换前后传输次数/秒 | 60 → 120 | 60 → 118 |
| 直出就绪，内核秒 | 74.757 | 74.744 |
| 末次完整窗口的累计直出帧 | 3,829 | 2,824 |
| 完整窗口数 | 44 | 33 |
| 有效间隔数 / 有效时间 | 3,804 / 44.418 s | 2,805 / 33.488 s |
| 活动平均 FPS | 85.64 | 83.76 |
| 最快窗口 FPS | 117.3 | 118.3 |
| 最快窗口 p50 / p95 / p99，毫秒 | 8.304 / 8.578 / 16.602 | 8.317 / 8.524 / 16.484 |
| repeat / late / idle | 1,539 / 235 / 22 | 1,223 / 321 / 16 |
| 工作线程回退 / 最近一次抽样时回面板次数 | 0 / 2 | 0 / 2 |

第二轮第 2,048 次翻帧抽样时无等待超时或 SMMU 故障。130.564 秒和 134.111 秒的累计帧号及窗口各字段完全相同，只计一次。两轮交互和统计时长不同，平均 FPS 差值不能直接作为关闭提前释放的性能代价。第二轮 late 占有效间隔比例约 11.4%，第一轮约 6.2%，后续需要固定滑动负载比较。两轮各执行一次，当前证据支持将提前释放作为优先排查项，无法排除其他原因。

两轮 DSI0 控制器都报告 NOP 和至少三次 0x51 亮度 DMA 完成。没有光学测量或面板回读。IORegistry 显示最小和最大间隔均为 35791394（32.32 定点秒，约 8.33 ms），步长为零，MaxNumLayers 为 1。未出现 TimingElements，仍有超过 110 FPS 的窗口。暂不补 macOS 时序容器。历史对照 ram12-wuji500-1 在 97.671 秒切换传输，本次约提前 48.6 秒，不能据此推算系统启动加速。

第二轮镜像 SHA-256 为 7b60f904518f1c695395114cb648609ecc9494ac5ce3e4efaddcd0a6dfe45f1c。

## 第三轮的同步与检查时机

正常显示流程中，GPU 写完画面、显示控制器完成寄存器写入、显示控制器开始使用新缓冲区是三个独立事件。[Linux DRM KMS 的 flip_done 和 hw_done](https://docs.kernel.org/gpu/drm-kms.html#c.drm_crtc_commit) 也区分后两者。Wuji 用 GPU fence、CTL_FLUSH 清零和双 VIG 当前地址来判断。early-retire=0 避免合成器过早收到交换完成通知。检查固件交接地址、步幅和双管线布局是这台设备的适配约束，不能泛化到其他面板。

在写入新地址并提交后，先立即检查一次。如果上一帧已确认且传输计数没变，线程等到上一次确认后 7.3 ms 再密集检查。不会推迟 GPU 工作或寄存器提交。若已经跨帧、切回面板或首帧尚未定位，走普通轮询。50 ms 超时按单调时钟计算。缺少有效 fence 时回到拷贝。

新增统计 fence8 统计等 GPU 至少约 8.33 ms 的间隔，post 统计写入提交后超过一次传输的额外次数，long20 统计 20 至 100 ms 的有效帧间隔。三个计数可能重叠。paced 是使用定时唤醒的累计次数，polls 是锁存检查累计次数。高帧率窗口按 p50 小于 10 ms 筛选，分位数先逐窗口计算，再取各窗口的中位数。

### 设备结果

第三轮 captures/wuji-display120-3，用户反馈桌面正常，UFO 测试不稳定。设备通过临时启动进入系统，SpringBoard、backboardd、wifid 和 bluetoothd 均在运行。三次读取刷新属性一致，触控有连续按下记录，结束后主动重启，Android 启动完成。UFS 成功导出新日志，未进行存储压力测试。没有刷入分区。

- 第 49.090 秒 INTF1 从 60 切至 120 次传输/秒。第 74.730 秒确认延后交换完成、GPU 同步、双管线步幅和定时检查，bank 2 已就绪。DSI NOP 和三条亮度命令有完成记录。
- 最后一个完整窗口累计 5,918 次直出，工作线程回退为 0。第 5,120 次翻帧抽样记录了 3,947 次定时等待、82,447 次锁存检查、2 次回面板缓冲区，GPU 等待超时、锁存超时和 SMMU 故障均为 0。GPU 固定 500 MHz。正常路径已上机，错配拒绝路径仅用提取自本次源码的检查条件离线模拟。
- 去掉关机时重放的三个相同窗口。61 个完整窗口共 5,893 个有效间隔，61.557 秒，平均 95.73 FPS，最快窗口 119.3 FPS。88 次 GPU 等待达到 8.33 ms，249 个间隔达到 20 ms，另有 22 次超过 100 ms 的间隔未计入活动平均值。
- 本轮 WebKit.GPU 在约第 111.75 秒启动。以结束时间在第 130 至 157 秒内的 27 个完整窗口为例，帧率在 101.4 至 119.3 FPS 间，平均 112.88 FPS。3,069 个有效间隔出现 202 次重复传输，其中交帧后额外传输为 11 次，提交后额外传输为 0，GPU 等待达到 8.33 ms 为 0。这段数据没有与网页回调对时，不能当作 TestUFO 自报的 FPS 或归因于某个浏览器。下一步需采集网页回调与合成器的交帧时点。[TestUFO 浏览器说明](https://www.testufo.com/browser.html)列出了 Safari 帧率偏好和其他应用负载等影响因素。

| 高帧率窗口 | 第二轮 | 第三轮 |
|---|---:|---:|
| 窗口数 | 25 | 54 |
| 有效平均 FPS | 97.80 | 102.89 |
| 每百个间隔交帧后额外传输次数 | 10.63 | 5.18 |
| 窗口 p95 的中位数，毫秒 | 16.805 | 16.691 |
| 窗口 p99 的中位数，毫秒 | 33.274 | 20.801 |

两轮时长和交互不同，观察到的差异不能直接归因于定时等待。持续 120 FPS 仍未达成。

### 日常配置与回退

board.toml 采用 wuji-f=0x25aa01ae、early-retire=0、wdma=1，保留 wuji-autoreset=900。恢复原拷贝路径时将 wuji-f 改回 0x25a201ae，删除 early-retire=0 和 wdma=1，可恢复 log-sys=1 和 log-audio=1。单独省略 wdma=1 则保留直出、亮度走 FIFO。默认 seed 重置变体去掉 wdma 和 offline-hid-auto-home 以适应参数长度限制。

在设备仓库用 bash scripts/build/package27.sh 构建，设置 WUJI_GOP_DIR 为本地 f39d82b。工作区 images/wuji-display-paced/boot.img 经 scripts/wuji-cycle.sh 临时测试，测试计时为 240 秒。images/wuji-display-main/boot.img 恢复日常计时并完成离线校验，两份内核 SHA-256 均为 27cd5afea54b2ea5ca842e2403ecb97c53c0775172cd0238bae17f4a4d67e010。复查命令如下。

```sh
python3 scripts/wuji-frame-report.py ../captures/wuji-display120-2 ../captures/wuji-display120-3
```
