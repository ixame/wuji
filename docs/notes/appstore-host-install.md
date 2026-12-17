# App Store IPA 主机侧安装链路

> 设备内版本（Safari 登录、设备内 ipatool/unfairplay/AppSync 安装）见
> [wujistore-on-device.md](wujistore-on-device.md)。

2026-12-18。这是 ios-hyper `installerd.m` 的 App Store GET 流程在 wuji 上的主机侧适配：
Mac 负责下载和解密，wuji 只负责接收 AppSync 安装。它不植入 App Store 页面，也不运行
ios-hyper 的 `sapd` / `installerd` / `inject_store` 注入层。

```text
ipatool（当前 Apple ID）
   -> 加密 IPA
unfairplay（当前 Mac 的 enrollment）
   -> setup（首次）/ decrypt
   -> 已解密 IPA
scripts/wuji-install-ipa.sh -> ideviceinstaller -> wuji AppSync
```

## 前置条件

- 这台 Mac 的 App Store 已登录你自己的 Apple ID，并且安装并打开过至少一个
  iPhone/iPad 应用，Mac 上已经存在 FairPlay enrollment。
- wuji 使用带 AppSync 的镜像：`wuji-f` 要包含 `0x20000000`（AppSync）和
  `0x100`（XDCI/USB）。例如默认 `0x5aa01ae` 加上 AppSync 是 `0x25aa01ae`。
  本机已构建一个同时启用 F1 和 AppSync 的测试镜像
  `images/appstore-ready/boot.img`，`wuji-f=0x35aa01ae`。
- 设备已和 Mac 配对：`idevicepair validate` 成功，`idevice_id -l` 能看到设备。
- `ipatool`、`ideviceinstaller` 和 `unzip` 在 PATH；宿主还应有 `unfairplay`。
- `secrets/enrollment.snapshot` 只属于这台 Mac/这个 enrollment，必须保持
  mode 600，不能提交或分享。模型目录 `secrets/unfairplay-model` 同理是 mode 700。

## 一次性准备

本机已构建 `build-state/bin/unfairplay`（固定上游
`DrWhax/unfairplay` @ `ff1743a2983a81f4b4f6dcd0742786b92f4bc524`），可用下列脚本重建：

```sh
cd /Users/huhu/code/unixnu/wuji
scripts/build-unfairplay-host.sh
```

当前 Mac 已通过 Homebrew 安装 `ipatool 2.8.1`；如丢失可 `brew install ipatool`。

**导出 enrollment 需要管理员权限**，必须在你自己的 Terminal 里运行并输入 macOS
管理员密码（脚本无法在这个非交互环境代输密码）。它会读 `/private/var/db/fpsd`：

```sh
cd /Users/huhu/code/unixnu
sudo build-state/bin/unfairplay export-enrollment \
  --output "$PWD/secrets/enrollment.snapshot"
```

`unfairplay export-enrollment` 不会覆盖已有文件。成功后确认权限：

```sh
chmod 600 secrets/enrollment.snapshot
```

登录 App Store 下载账号（交互式输入，不要把密码放在命令参数或历史里；2FA 也在这里输入）：

```sh
ipatool auth login
ipatool auth info
```

## 安装

```sh
cd /Users/huhu/code/unixnu/wuji
scripts/wuji-appstore-install.sh com.example.bundle-id
```

脚本依次：

0. 未登录 `ipatool` 时先运行 `ipatool auth login`（会交互式地问 Apple ID 密码和 2FA，
   本脚本不接收也不保存这些值）。
1. 用 `ipatool download --bundle-identifier ID --platform ipad --purchase` 把加密 IPA
   下到 `build-state/appstore.*` 临时目录；只有 free 或账号已拥有的应用才会成功。
2. 如果 `secrets/unfairplay-model` 为空，执行
   `unfairplay setup --enrollment secrets/enrollment.snapshot --ipa <encrypted> --model-dir ...`。
   同一 enrollment 的后续应用复用该目录里的模型。
3. 执行 `unfairplay decrypt --input <encrypted> --output <decrypted> --model <model-dir>`，
   校验产物是合法 zip。
4. 调 `scripts/wuji-install-ipa.sh` 通过 `ideviceinstaller` / AppSync 安装。
   成功或失败后临时目录都会删除；`WUJI_APPSTORE_KEEP=1` 可保留用于排查。

可选环境变量：

| 变量 | 作用 |
| --- | --- |
| `WUJI_UDID` | 多设备时传给 `ideviceinstaller -u` |
| `WUJI_APPSTORE_PLATFORM` | 默认 `ipad` |
| `WUJI_APPSTORE_PURCHASE=0` | 不给 `ipatool` 加 `--purchase` |
| `WUJI_APPSTORE_KEEP=1` | 保留加密/解密 IPA 和日志，手工删除 |
| `WUJI_APPSTORE_LOCAL_IPA` | 跳过 `ipatool`，解密一个已经下载的 IPA |
| `WUJI_ENROLLMENT` | 非默认 snapshot 路径 |
| `WUJI_UNFAIRPLAY_MODEL_DIR` | 非默认模型目录 |
| `UNFAIRPLAY` / `IPATOOL` | 显式指定二进制路径 |

已有同账号的加密 IPA 时可以直接：

```sh
WUJI_APPSTORE_LOCAL_IPA="$PWD/SomeApp.ipa" scripts/wuji-appstore-install.sh com.example.bundle-id
```

## 故障点

- `no Mac FairPlay enrollment snapshot`：还没有执行上面带 `sudo` 的导出命令。
- `ipatool` 登录会被脚本自动拉起；如果半途退出，手动 `ipatool auth login` 后重试。
- `unfairplay setup failed`：snapshot 与下载账号不是同一 enrollment，或该 IPA 的
  `SC_Info` 布局不受当前 unfairplay 版本支持。不要把不同账号/HW 的 snapshot 拼在一起。
- 解密成功但安装失败：先确认镜像确实有 AppSync、USB XDCI 和已配对；查看
  `ideviceinstaller` 的输出与设备端 `[appsync-trust]` / installd 日志。
- 模型目录已有旧模型但解密失败：备份后移走 `secrets/unfairplay-model`，重新走一次
  setup。不要删除 enrollment snapshot 本身。

## 已验证 / 未验证

- 最终测试镜像：`images/appstore-ready/boot.img` 与 `images/apple-id-login/boot.img`，
  sha256 `688485cf02c050966e90c5b66b58b1d8be1d453127a2c233de5d5930134e1291`；
  它由当前 `main` 的 156 补丁、44 项 prelink closure（含 `FairPlayIOKit`）、
  addon17m（含 AppSync 运行层）构建，`wuji-f=0x35aa01ae`。
  这一版同时包含 F2/F3：`adid` 与 `fairplayd.A2` 不再被 `lite=1` 禁用。
  上一版不含 F2/F3 的 AppSync 镜像保留在 `images/appstore-ready-f1/boot.img`
  （sha256 `956bad28292e92d853422ba44eb730f12910a9d0db1b9fd89cbf2aad12d64e71`）。
- `scripts/wuji-appstore-install.sh` 在缺少 `ipatool` 登录时会自动执行
  `ipatool auth login`（交互式输入密码和 2FA），然后继续下载。
- 已在本机构建 `unfairplay` ff1743a、安装 `ipatool 2.8.1`。
- `unfairplay doctor --ipa <现有 App Store IPA>` 能识别 SINF 和页许可；在 snapshot
  导出前，它正确报告 `native_state_accessible=false`。
- 当前 Mac 已生成 `secrets/enrollment.snapshot`（Mac 27.2、26B123；SIDB 629 B，
  mode 600）。它的 SIDB 有一个 `user` 选择器，但三个 i4Tools IPA 的 selector
  都与之不同：`unfairplay setup` 在 Chrome、Edge、QQ 浏览器上都同样报
  `missing SIDB route tag "user"`。这不是解码器故障，是当前 Mac App Store
  账号与这些 IPA 的下载账号/enrollment 不同。
- 下一步要用 **同一个** Apple ID：在 Mac App Store 登录该账号（或给 `ipatool`
  登录该账号后重新下载/从该账号的已购列表下载），让 IPA 的 SIDB selector 与
  snapshot 一致，再跑 `setup`。不要把不同账号的 snapshot 和 IPA 混用。
- 所以在 selector 匹配的 IPA 到手前，setup、decrypt 和 device install 还没有
  端到端结果；`wuji-appstore-install.sh` 的本地 IPA 分支已经在 selector 不匹配
  时正确失败关闭。
- 目标 App Store 应用运行后是否受账号/设备服务检查影响，不做保证；这条链路只解决
  下载、FairPlay 解密和 AppSync 安装。
