# 解决黑苹果单向隔空投送 / 单向复制粘贴，实现双向隔空与双向剪贴板

在 BCM94352Z 这张老网卡上，macOS 的隔空投送（AirDrop）和通用剪贴板（Handoff / Universal Clipboard）长期只能单向：Mac 能找到 iPhone，iPhone 找不到 Mac；Mac 复制、iPhone 粘贴不通。本文记录问题怎么出现、怎么定位、以及 BtRetryFixup v5 做了什么。

## 硬件配置（实机）

- 主板：MSI X470 Gaming Plus Max
- CPU：AMD Ryzen 7 3700X
- 显卡：RX 590 GME 刷 RX 580 VBIOS
- 内存：2×8GB DDR4-3200
- 网卡：BCM94352Z（Lenovo 拆机件，FRU 04X6020），Wi-Fi 为 BCM4352，蓝牙为 BCM20702A0，蓝牙固件 v5747（BrcmPatchRAM 注入）
- 蓝牙 USB 走主板 JUSB1，USB 映射 HS05 标记 255（internal），双天线

## 问题怎么出现的

1. **单向隔空 / 单向剪贴板**：伪身份（改版 BlueToolFixup + `-btlfxboardid -btlfxallowanyaddr -btlfxchipsetdetection` + NVRAM `btlfx-product-name=BCM20702A0` 等）缺一不可；缺 product-name 时芯片显示 THIRD_PARTY_DONGLE，Mac→iPhone 方向不通。补齐后仍间歇单向。
2. **bluetoothd 周期性重启**：约每 12–20 分钟 bluetoothd 自重启一次（reason=654），耳机掉线、隔空/剪贴板随之断。看门狗、kext 顺序、控制器切换变量都试过，没治住。
3. **单广告槽竞争**（已证实）：BCM20702 是蓝牙 4.0，只有一个 LE 广告槽。`SupportsMultipleAdvertising=false` 必须写入两个 `com.apple.MobileBluetooth.debug` 域并回读确认；AirPlay 接收器开启会挤占剪贴板广告，剪贴板变单向（实测复现），必须关闭。

## 参考什么结论编译出 v5

用 PacketLogger 抓包定案（已证实，非推断）：

- `rapportd` 会周期性对 Apple Watch 发起自动连接重试；
- 发出的旧版 LE Create Connection 命令（opcode `0x200D`）被 BCM20702 固件以 HCI 错误 `0x0C`（Command Disallowed）拒绝，日志里表现为 STATUS 712；
- bluetoothd 对同一目标重试 **11 次**后，判定控制器异常，以 **reason=654** 主动重启自己；
- 抓包中零扩展命令，因此「改走扩展连接」的方案被证伪关闭；
- Watch 关 Wi-Fi 不能阻止重试（蓝牙始终开着）。

结论：固件本身没死，是 bluetoothd 的重试上限逻辑把「命令被拒」误判成「控制器死了」。修法不该动固件，该拦住那次自重启。

## BtRetryFixup v5 干了什么

一个 Lilu 插件，在 bluetoothd 进程内存里定位重试计数逻辑的特征码（41 字节上下文，唯一命中才生效，零命中安全无操作），把达到 11 次上限后跳向 reason=654 重启的那条条件跳转（`jae`）改成 `nop nop`。

- 只改内存代码页：不写固件、不碰寄存器/电压/发射功率，烧卡风险评估为基本为零；
- 重试风暴被吸收，bluetoothd 不再自重启，耳机不断、隔空/剪贴板保持双向；
- 代价（已证实）：固件真死时 bluetoothd 不会靠这条路径自愈，见下方脚本兜底；
- 依赖 Lilu ≥ 1.4.7，config.plist 中排在 BlueToolFixup 之后；boot-arg `-btrfoff` 禁用，`-btrfdbg` 调试日志。构建：Mac 上进入 BtRetryFixup 目录运行 `./build.sh`。

## 实机状态：在哪个系统上实现过（2026-12-28 对齐）

双系统共用同一张 BCM94352Z，各有独立 ESP，现均为 SimpleBCM 1.2.1 免根补丁 Wi-Fi 路线 + BtRetryFixup v5 + 单广播设置。**Wi-Fi 正常，蓝牙不会掉**：bluetoothd 零自重启，耳机戴着长时间不断，隔空投送与通用剪贴板双向全通。

- **macOS Sequoia 15.8.5（实测全通）**：多轮开机零 reason=654，重试风暴被吸收。2026-12-28 从 OCLP-Mod 根补丁路线切到 SimpleBCM 免根补丁后复测：Wi-Fi 正常、隔空/剪贴板双向全通、热点可开（根补丁路线开热点会内核 panic）、手动睡眠唤醒后全部正常（唤醒守护 killall 一次，进程只换一次，剪贴板与手机搜 Mac 均通）。
- **macOS Tahoe 26.7.5 / 25G450（实机已装 v5，全通）**：先离线验证 41 字节特征码唯一命中、结构与 Sequoia 同构，2026-12-28 上机后实测 `BtRetryState=applied`，4990 行 STATUS 712 被吸收、零 reason=654，隔空/剪贴板双向全通；热点开关后复测全通；睡眠唤醒后全通，戴着的耳机自动连回。`btlfx-product-name` 对齐为字符串 `BCM20702A0` 并加入 Delete、Reset NVRAM 后重启复测全通，该轮 UHE 未出现。
- **UHE 说明（已修正模型）**：离线逆向确认 Exceed 与 UHE 是同一拒绝计数器回调的两个出口——第一次被拒异步派发 UHE 检查，攒满 11 次走 Exceed 重启；v5 只堵 Exceed 出口。当前身份下 UHE 未再出现，但长跑稳定性仍在观察，未定版；再堵 UHE 的 v6 只是判别实验设计，未做未装。

## 还发现的蓝牙自动连接问题（未根治）

- 耳机（OPPO Enco Free4，双设备同时连 iPhone）入仓久置再戴上、或开机后，不自动回连 Mac，手动点连接通常能连；偶尔手动也失败并弹窗「忽略此设备重新连接」，忽略后重新配对立刻恢复。该症状在装 v5 之前就存在，双系统都出现，与重试重启链不是同一条链。
- 2026-12-28 晚实证一次钥匙失效：刚重新配对连上、戴着睡眠、唤醒守护 killall bluetoothd 后又弹忽略；配对记录仍在列表中，日志实证 `BT_ERROR_INVALID_LINK_KEY`，手动连接失败。即这一次配对钥匙确实对不上，不是记录被删，也不是入仓窗口问题。
- 失效原因未定案。候选（推断）：killall 时 link key 未落盘、睡眠期间双设备侧刷新钥匙、双系统共用同一控制器地址导致耳机侧钥匙互相作废、伪装身份绑定漂移。判别实验（关唤醒守护睡一次对照等）待做。
- 缓解方向：重连守护改成未连接时定期尝试、失败退避（改版包已备，未装）；弹窗时先手动连接一次，不要先点忽略。

## 睡眠唤醒

睡眠唤醒后蓝牙会僵死（开关显示开、实际失灵，隔空/剪贴板全断，耳机假连接无声），bluetoothd 不自重启。已用脚本解决，唤醒后全部正常：Sequoia 手动睡眠、闲置休眠出门回来均实测接住，2026-12-28 SimpleBCM 路线下手动睡眠唤醒复测通过；Tahoe 26 睡眠唤醒后全通、耳机自动连回。

## 无法根治的问题，用什么办法处理的

| 问题 | 处理办法 |
|---|---|
| 睡眠唤醒蓝牙僵死 | **BtWakeFix**：LaunchDaemon 监听唤醒，6 秒后 `killall bluetoothd`，让系统拉起新进程 |
| 耳机掉线不自动回连 | **earphone-reconnect**：blueutil + LaunchAgent 每 10 秒尝试拉回（耳机 5 分钟窗口） |
| 耳机配对钥匙失效 | 无自动办法，手动忽略后重新配对 |
| 剪贴板偶尔卡住 | `killall useractivityd sharingd pboard`，有时能救，非保证 |
| Watch 解锁 | 这张卡上测两次不工作，保持关闭 |
| macOS 内开关 Wi-Fi | 会弄死蓝牙，不要开关；重启可恢复 |

## 仓库内容

只上传 v5 源码与本文，不带编译产物、不带其他脚本。

- `BtRetryFixup/` — v5 完整源码与构建脚本（`BtRetryFixup.cpp`、`Info.plist`、`build.sh`、Xcode 工程）
- `README.md` — 本文

kext 名称与版本（文字说明，仓库不附带 kext 二进制）：

- kext 名称：`BtRetryFixup.kext`
- 迭代版本：v5（第五版实验工程，实机运行的就是这一版）
- kext 内部版本号（CFBundleShortVersionString / CFBundleVersion）：`1.0.0`
- Bundle ID：`com.btfix.BtRetryFixup`——这是 kext 的唯一标识，写在 `Info.plist` 的 `CFBundleIdentifier` 里，OpenCore 和系统靠它区分和加载这个 kext；`com.btfix` 是占位前缀，`BtRetryFixup` 是插件名。**使用者应把 Bundle ID 改成自己实机机器名称对应的标识**（例如 `com.<你的机器名>.BtRetryFixup`），改时源码 `Info.plist` 与 Xcode 工程的 `PRODUCT_BUNDLE_IDENTIFIER` / `MODULE_NAME` 一起改，同步改 OpenCore `config.plist` 里对该 kext 的引用，然后重新编译再装入 EFI。

睡眠唤醒等问题的脚本兜底（BtWakeFix、earphone-reconnect）只在上文文字说明，不随本仓库上传。

## 风险声明

实验性项目，只在上述实机验证过。改的是系统守护进程的内存代码，系统小版本更新后特征码可能失效（失效时插件自动无操作）。不解决 0x200D 被拒根因，rapportd 连手表仍失败。使用前备份 EFI。
