# Wuji Store：设备内 Apple ID 登录与 App Store 下载/安装

2026-12-18。这条路径不依赖 Mac 上的 `ipatool` 或 `unfairplay`：平板启动后，
在设备上打开 Wuji Store（或 Safari 打开 `http://127.0.0.1:8099/`），输入 Apple ID、
密码和 2FA，然后像 App Store 一样浏览、获取，下载、解密和 AppSync 安装都在设备内完成。

它移植的是 ios-hyper 的 `storepages.m` 界面和 `installerd.m` 的 socket/GET 链路：
`ipatool` 登录/下载 → `unfairplay` → wuji 的 `unixnu-appinst`。`storepages.m` 从
ios-hyper 的 `2f6edc0` 直接编译（它自己已能呈现原生五标签 UITabBarController，不再
需要注入真实 App Store）。只改了构造函数里的进程名和 storefront 国家来源。

## 组成

| 部分 | 位置 |
| --- | --- |
| 常驻服务 + HTTP 备用页 | `tools/wujistore/main.go` → `/usr/libexec/wujistored`（AppSync overlay） |
| App Store 界面 | `tools/wujistore-app/` → `WujiStore.app`（`storepages.m`，由 Mac 侧 `ideviceinstaller` 安装一次） |
| iOS `ipatool` | `/usr/libexec/ipatool`（AppSync overlay） |
| iOS `unfairplay` | `/usr/libexec/unfairplay`（AppSync overlay） |
| LaunchDaemon | `org.unixnu.wujistore`，加入现有的签名 `xpc/launchd.plist` |
| 私有状态 | `/var/mobile/Library/WujiStore/`（mode 700；enrollment 600，model 700） |
| addon 打包 | `scripts/stage-wujistore-runtime.py` |

`wujistored` 监听 `127.0.0.1:8099`，并创建
`/var/run/com.ioshyper.installerd.sock`（mode 0666）供 app 使用。socket 协议是
ios-hyper installerd 的 `ACCOUNT`、`LOGIN base64(...)`、`GET BUNDLEID SIZE`、
`INSTALL path` 子集；回 `progress N text`、`done ...`、`error ...`。HTTP 页面保留作
无 app 时的备用入口，有三个动作：
独立 WujiStore app 在沙盒里不能连 `/var/run`，所以同一文本协议另开在
`127.0.0.1:8098`（loopback TCP）；`storepages.m` 的两处连接由 `AF_UNIX` 改为
`AF_INET/127.0.0.1:8098`。

1. `ipatool --non-interactive auth login --email ... --password-stdin [--auth-code ...]`。
   密码只走标准输入；服务不把请求体或密码写日志。需要 2FA 时，页面要求再次提交
   密码和验证码（服务不跨请求保存密码）。
2. `ipatool download --bundle-identifier ID --platform ipad --purchase --output ...`。
   只有免费或同一账号已购买的应用可用；不处理付费购买。
3. 首次下载用 `unfairplay setup --enrollment ... --ipa ... --model-dir ...` 生成模型；
   再 `unfairplay decrypt ... --model ...`，最后 `/usr/libexec/unixnu-appinst <ipa>`。

## 启动与使用

1. RAM 启动 `images/wujistore-final/boot.img`（不刷分区）。
   镜像的 `wuji-f=0x25aa01fe`：当前默认 `0x5aa01fe`（传感器 0x40 等）+ AppSync
   `0x20000000`。AppSync 的 `/usr/libexec` overlay 提供 `unixnu-appinst`。这条路线
   不需要 F1/F2/F3（`0x10000000`，系统 Apple ID daemon 放行）：设备内 ipatool 用
   自己的 keychain item，不依赖系统 Settings 登录。
2. 在设备上加入 Wi-Fi（当前 Wi-Fi 密码/关联需要人工操作）。
3. Mac 侧安装一次商店 app：

   ```sh
   cd /Users/huhu/code/unixnu/wuji
   scripts/wuji-install-ipa.sh ../build-state/wujistore-app/WujiStore.ipa
   ```

   该 IPA 的 `application-identifier` 是 `WUJI000000.com.wuji.wujistore`。
   `wujistored` 另有 `GET /api/open?bundle=com.wuji.wujistore`（或 POST），调用
   `/usr/libexec/wuji-appopen`（`LSApplicationWorkspace openApplicationWithBundleID:`）
   把 app 带到前台（仅设备已解锁时；锁屏时 SpringBoard 回 `RequestDenied / Locked`）。
   这也可用于 Mac 侧通过 `iproxy 18098:8099` 做无 USB DDI 的验证。
4. 主屏打开 **Wuji Store**。也可以回到 Safari 打开 `http://127.0.0.1:8099/`
   作为备用。
5. 输入与 Mac App Store 属于**同一个 Apple ID/enrollment** 的账号、密码、2FA。
   ipatool 自己的 keychain item 会保存登录状态（不是系统设置里的 Apple ID）。
6. 在 Wuji Store 的 Today/Games/Apps/Search 里浏览并点 GET，等待
   `download → setup → decrypt → install` 完成；也可以直接输入 bundle ID。
   装好后应用从主屏启动。

`wujistored` 会把 `secrets/enrollment.snapshot` 用编译时 `-ldflags` 嵌入
`wujistored` 二进制，运行时解到 `/var/mobile/Library/WujiStore/enrollment.snapshot`
（600）。快照不进入 addon 的普通文件区、不进 git。

## 构建链

- **unfairplay**：`DrWhax/unfairplay @ ff1743a2983a81f4b4f6dcd0742786b92f4bc524`，
 应用 ios-hyper 的 `external/unfairplay/unfairplay-ff1743a.patch`（允许 `GOOS=ios`），
  `GOOS=ios GOARCH=arm64 CGO_ENABLED=1` 构建，`codesign` ad-hoc。
- **ipatool**：`majd/ipatool @ 3b02b4c55576562f2a55284cda9db9a4411d3067`，应用
  ios-hyper 的 `external/ipatool/ipatool-3b02b4c.patch`；Unicorn 2.1.4 加
  `tools/patches/unicorn-ios.patch`。为 Xcode 27.2 的 clang 额外做了两处本地兼容：
  `int128.h` 的旧 `typedef Int128 __int128_t` 在 `__clang__` 下不再定义；给 Unicorn C
  编译加 `-include sys/mman.h -DCONFIG_POSIX_MEMALIGN=1` 并安装 `pkg-config`。
  **Unicorn 必须用 `-DUNICORN_ARCH=aarch64`**（ios-hyper 的
  `external/ipatool/build.sh` 用的是这个）；ipatool 的 anisette 总是
  `uc_open(UC_ARCH_ARM64=2)`。ipatool 上游 `tools/build-ios.sh` 的
  `UNICORN_ARCH=x86` 会让设备登录报
  `create arm64 emulator: unicorn error 2: Invalid/unsupported architecture
  (UC_ERR_ARCH)`。我第一次照上游用了 x86，这是后来登录失败的根因。
  iOS 签名 entitlement 来自上游 `resources/ios-entitlements.plist`，并加
  `dynamic-codesigning=true`（ios-hyper 的构建也加这个供 Unicorn 使用）。
- **wujistored**：`tools/wujistore` 纯 Go；iOS 构建：
  `GOOS=ios GOARCH=arm64 CGO_ENABLED=1`。用
  `-ldflags '-s -w -X main.enrollmentBlob=<base64(snapshot)>'` 嵌入本机快照。
  二进制在 `build-state/ios-bin/wujistored`（私有测试构建，不进 git）。
- **WujiStore.app**：`tools/wujistore-app/build.sh` 从
  `refs/ios-hyper/components/store/storepages.m` 复制并改两处（可执行名
  `WujiStore`；`kStoreCountry` 改读 `http://127.0.0.1:8099/api/storefront`，回退到
  `NSUserDefaults` 的 `WujiStoreCountry` 再回退到设备 locale），加一个带场景的
  `main.m`，链接 UIKit/Foundation/QuartzCore/CoreGraphics，ad-hoc 签名并打包 IPA。
  输出 `build-state/wujistore-app/WujiStore.ipa`（约 123 KB）。同一脚本编译
  `wuji-appopen`（Foundation，约 66 KB），由 addon 放进 `/usr/libexec`。
- **addon**：

  ```sh
  python3 scripts/stage-wujistore-runtime.py ../addons/addon17m-fixsupp ../build-state/ios-bin ../addons/wujistore
  ```

  脚本将 `ipatool`/`unfairplay`/`wujistored`/`wuji-appopen` 全放进
  `appsync/libexec/`（挂到 `/usr/libexec`），在 launchd cache 中加入
  `org.unixnu.wujistore`（指向 `/usr/libexec/wujistored`），保留其余 daemon，追加新
  CDHash 到 owner trust。addon 约 63.2 MB（上限 64 MiB）。`addon17m-fixsupp` 是
  `addon17m` 加上从 `addon18` 拷出的正确 `wifi-bin/unixnu-wpa_supplicant`。

  第一版把 `wujistored` 放在 `/private/var/ngpu/appstore/`，启动时被 xpcproxy 的
  system policy 拒绝 `process-exec*`；AppSync overlay 的 `/usr/libexec` 是 launchd
  可执行的路径。

`board.toml` 的 `payload.size_mib` 因此从 144 升到 176（payload 文件 153 MiB）。
镜像需要带 AppSync；本镜像用 `0x25aa01fe`。

## 已知边界

- Wuji Store 的界面是 ios-hyper 的 `storepages.m`：Apple 公共 RSS 榜单 + iTunes lookup
  + 搜索，不是 Apple 的私有 App Store 目录。Arcade 标签实际是第三方 repo 的 Sources。
- storefront 国家优先取 ipatool 登录账号的 `storeFront`，经 `storefront.go` 的
  ipatool 静态表转成两位国家码；没登录时回退 `WujiStoreCountry` 默认值/设备 locale。
- 登录的是 ipatool 的 App Store 账号，不是 Settings 里的系统 Apple ID 登录。
- 不依赖前面 F2/F3 的 `adid`/`fairplayd.A2` 放行，也不修复无 passcode 的
  `akd`/`accountsd` keychain class 问题。
- 需要设备能联网、系统时间正确，且快照与 ipatool 登录账号的 selector 一致。
- 当前是 test 形态：本机 localhost、明文 HTTP（仅 127.0.0.1）、单任务队列；无远程
  或网络监听。不要把 8099 暴露出去。
- 第一次启动已验证到 launchd：日志显示 xpcproxy 拒绝旧 `/private/var` 路径，随后改
  为 `/usr/libexec`。
- 2026-12-18 03:14 设备结果（当时镜像 sha256
  `db60b31046f5238b8526ba7c80f68b5fe33108b19347b5aa3cb1df91653a6e11`；之后只移除
  `wuji-appopen` 里未工作的 FBSSystemService 解锁实验，得到
  `1603d716fc99095522dd8f86047f485dcc242e8ec5a4ca564119dfcd910ba6e9`，app 与
  wujistored 未变，未因这处 helper 改动再上机）：
  `/api/status`、`/api/storefront` 返回 200；`ideviceinstaller upgrade` 成功安装并保留
  `com.wuji.wujistore`；打开后 `idevicesyslog pidlist` 显示 `WujiStore` 为 370，统一
  日志有 WujiStore 进程、`127.0.0.1:8099` 和 Apple RSS/lookup 的连接，用户触点也进入
  WujiStore；进程保持运行。storepages UI 本身（Today/Games/Apps/Search）已跑起来。
- **WiFi 回归的根因**：上机用的这两个镜像都基于 `addons/addon17m`；它的
  `wifi-bin/unixnu-wpa_supplicant` 被一个 88 KB 的 `wujimotion` 测试二进制覆盖了
  (`Identifier=wujimotion-…`)，不是 wpa_supplicant。日志里 `wifi` 只有
  `control owner 0 opens 0`、`frames 0`，`wifid` 自然扫不到网络。`addon18m` 的同名
  文件也被一个 `wujivideo` 二进制覆盖；只有 `addons/addon18` 的 879 KB、arm64e、
  `Identifier=org.unixnu.wifi.supplicant`（wpa_supplicant 2.12，CDHash
  `f3156526…`，与 `wifi-service.json` 一致）才是正确文件。
- 03:28 用 **干净的 main（9ac699b；未带另一 agent 的 0086 实验补丁）+ addon18** 重做
  addon 和镜像，sha256
  `32230d9d1c84a1d4a95548f1d7760514f7b81f794042cf450aeaf4da2ccc438b`。手工
  `fastboot boot` 后在我这里出现过 USB 不枚举并卡在 Apple logo；`addon18` 本身在
  main-v28 daily 的 `wuji-f=0x5aa01fe`（无 AppSync）验证过，不能据此说 addon18 坏。
  后续改用已验证可与 AppSync 启动的 `addon17m` 底座，只替换其中错误的
  `unixnu-wpa_supplicant`。
- 04:18 当前最终镜像（sha256
  `54741d159315d05e0764b655d975bb9824d1ac0591f443639ca08b36d62e2606`，干净 main
  `6e735f6` + `addon17m` 底座 + addon18 的正确 supplicant）已从 Android 启动：
  `wujistored` 为 69、`unixnu-wpa_supplicant` 为 288、`WujiStore` 为 391。
  `iproxy 18091:8098` 发送 `ACCOUNT\n` 返回 `error needlogin\n`，说明 sandbox app 的
  loopback TCP installer 通路已通。之前 “Sign in failed / The installer cannot be
  reached” 是旧 app 连 `/var/run` Unix socket 被沙盒拒绝；新 app 已安装。
- 这版 storepages 的 app 在解锁后从主屏图标打开即可（上方 `/api/open` 是可选辅助，
  仅在解锁时可靠）；安装 IPA 和打开过程已验证，但 **Apple ID 登录/2FA、`download →
  setup → decrypt → install` 还没有用真实账号验证**，这是当前唯一未完成的端到端步骤。
  另外，04:17 这轮 TCP 镜像的 BootLog 最终在约 752 s 出现
  `wifi-net: en0 address 192.168.31.182`，说明正确 supplicant 下 WiFi 能关联；它是在
  boot 后约 12.5 分钟才出现 IP 的（wifid 的扫描需要交互窗口/等待）。因此在这之前
  Sign In 会让 ipatool 无网络而失败；应先在 Settings → Wi-Fi 触发扫描并确认拿到 IP。
- 04:48 在设备上查到的真实登录错误（当时的 c7a6585e 镜像）：
  WiFi 尚未就绪时 dummy LOGIN 返回 `get Store machine identity: could not find
  network interfaces with a valid mac address`；WiFi 就绪后返回
  `prepare Apple authentication: ... create arm64 emulator: unicorn error 2:
  Invalid/unsupported architecture (UC_ERR_ARCH)`。**最后的失败是 Unicorn 少了
  aarch64 guest 后端，不是 WiFi/socket/序列号**。重新用
  `-DUNICORN_ARCH=aarch64` 构建 Unicorn 并重链后得到镜像
  `f85a803dcdaf33bdcba8b742a11de1617a60ae6d2ce2ec37667a8b3c50d83748`
  （干净 main `f00ffd2`）；因用户要求先不重启，这个镜像尚未上机验证。
- `idevicedebug`/`idevicescreenshot` 需要 DeveloperDiskImage，而 wuji 的只读 `/System`
  使 DDI 挂载失败（`Failed to create mount path /System/Developer: Read-only file
  system`）；因此验证用了设备内 `iproxy`、安装/进程序列、`idevicesyslog` 和 app 自身
  的 `storepages`/CoreUI 日志。App 没有资产目录（`Assets.car` 缺失）时 CoreUI 记 fault，
  但 UI 继续运行。
