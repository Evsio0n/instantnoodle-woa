# 日用系统的驱动

开发机（一加 8 IN2010）日用的 Windows 11 ARM64 上实际运行的自写驱动。源码只保留日用设置走到的路径：测试模式、诊断开关、试验代码和测试用的编译变体都已删掉；每个模块分成 `.c` 和只有声明的 `.h`。历史版本见 git 历史。

“上机”一栏：
- **相同**：用 [`build.py`](build.py) 从本目录编译，去掉签名、校验和与链接时间之后，与手机上日用的文件逐字节相同。
- **待试**：日用文件里新增的功能已经补进来，能编译，电脑上的测试通过，但这样编出的文件还没有在手机上运行过。日用文件本身含有同样的功能。
- **已试**：与日用文件不再逐字节相同。整理时删掉了模式、开关和日志，之后又修正了一批旧问题（见[下文](#修正的旧问题)）。改用编译器的中间代码逐个函数比对，差异都来自这两类改动；再把本目录编出的文件换到开发机上，代替日用文件跑完日用检查（视频、Edge、USB、90 Hz、旋转、充电、声音、传感器、Wi-Fi 地址），然后换回。`build.py` 记录的是这一版的哈希。

| 驱动 | 源码 | 作用 | 上机 |
| --- | --- | --- | --- |
| op8pep | [op8pep](op8pep/) | 自写的 PEP，装在高通 qcpep 的位置上，只覆盖一部分功能（自带 `build.sh`） | 待试，[说明](op8pep/README.md#与手机上版本的关系) |
| op8gov | [governor](governor/) | CPU 调频与温度上限，唯一写 EPSS 的驱动 | 已试 |
| op8pil | [pil](pil/) | GPU zap 与视频固件的加载、TrustZone 验证；EL2 下启动视频核心 | 已试 |
| op8venus | [video/op8venus](video/op8venus/) | Venus 硬件解码：H.264、HEVC、VP9 | 待试 |
| op8dxv | [video/op8dxv](video/op8dxv/) | 把 D3D11 视频解码接到 op8venus 的用户态层 | 待试 |
| op8qrtr | [qrtr](qrtr/) | SLPI 与 ADSP 共用的 QRTR 服务目录，并依序启动两个 DSP | 已试 |
| op8adsp | [adsp](adsp/) | 音频 DSP：启动、播放、录音、功放、通话的声音 | 待试 |
| op8audio | [windows-audio](windows-audio/) | Windows 扬声器与麦克风端点 | 已试 |
| op8slpi | [slpi](slpi/) | 传感器 DSP：启动、FastRPC、传感器订阅 | 已试 |
| op8sens | [sensors](sensors/) | 把样本变成 Windows 传感器 | 待试 |
| Op8Bt | [bluetooth](bluetooth/) | QCA6390 蓝牙传输 | 已试 |
| op8dpp | [wlan-mac](wlan-mac/) | Wi-Fi 使用本机 persist 分区里的 MAC | 已试 |
| Sy771 | [input/touch](input/) | 触摸屏 | 已试 |
| PonWake | [input/power-key](input/) | 电源键唤醒、音量键 | 相同（只有编进去的源码行号不同） |
| op8charge | [charger](charger/) | 充电控制器的电源与监测 | 已试 |
| op8usb | [usb](usb/) | USB 主机的 SMMU 路由与 OTG 供电 | 已试 |
| op8dpport | [typec](typec/) | USB-C 的 DisplayPort 连接器 | 已试 |
| op8dp | [displayport](displayport/) | USB-C 外接显示器：PD、DP Alt Mode、共用 PHY、AUX | 相同 |
| op8mdm | [modem](modem/) | SDX55 数据机：上网、双卡、短信、通话、Wi-Fi 通话、定位 | 待试，[说明](modem/README.md#构建与测试) |
| op8pd | [typec](typec/) | 较早的 USB PD 驱动，已由 op8dp 取代 | 不在日用，未试 |
| op8wd | [watchdog](watchdog/) | CPU 停转或中断风暴时主动蓝屏 | 已试 |
| Op8SmmuTrace、Op8PepPass | [filters](filters/) | 两支过滤驱动 | Op8SmmuTrace 相同，Op8PepPass 已试 |

## 修正的旧问题

整理之后的审查找出一批原有的问题。成功时走的路径不变，改的是失败处理和边界检查；细节见各目录的 README。

- op8adsp：录音结束时归还计时器精度请求；功放启动失败时报告失败（`RingErr=5`），不计入 `RingRuns`；先检查 APR 回复的长度再读取；功放容器按 NXP 的方法校验 CRC。
- op8audio：STOP 超时时保留缓冲区，等后端放手后再释放；启动失败时释放已分配的对象。
- op8slpi：GLINK 发送计数不再重复累加；`AccelEvents` 写入实际数目；样本回调建不起来时停止并报错；固件头不足 52 字节时拒绝。
- op8qrtr：`C:\op8` 不存在时按没有跳过请求处理；启动时先清掉上次的启动时间。
- 共用看门狗代码（op8slpi、op8adsp、op8pil、op8pep）：取不到跨驱动的同步事件时不启动看门狗。
- op8pil：EL2 下视频核心没有启动时，验证请求返回失败并关闭 PAS 9；持有 Venus 的句柄关闭时释放它。
- op8venus：控制器状态的错误位非零时启动失败。
- op8dxv：能力查询和建立解码器用同一套尺寸检查。
- op8gov：一轮读不到有效温度时保持当前上限，不再当作温度很低。
- op8wd：卸载时等风暴线程结束再关句柄。
- op8dpp：一行地址先完整校验再采用，同一接口以最后一条有效记录为准。
- op8sens：`SET_FEATURE` 的选择值超出 1–6 时拒绝。
- op8usb：不再只查前 128 个流组；Type-C 设定读不到或写不进时报错（`Err` 31、33、34），写入最多试三次。
- op8pd（不在日用，未上机）：只在成功时注册蓝屏回调；VDM 计时只取一次；HPD 通知失败时重试三次。

通话、短信与 Wi-Fi 通话用的普通程序在 [apps](../apps/README.md)。

日用系统另外使用高通的驱动。对 D3D11、D3D12 用户态驱动和 SMMU 驱动的修改见 [graphics](graphics/port.md#日用系统的修改)；本仓库不含任何高通文件。

下面这些目录不在日用路径上，保留作参考：
- [haptics](haptics/)：振动。日用版把这台手机的校准值写在代码里，所以这里保留从注册表读取校准值的版本；
- [audio](audio/)：功放诊断；
- [audio-dma](audio-dma/)：由 Windows 管理音频 DMA 的方案，尚未上机。

## 构建

```sh
python3 driver/build.py --wdk "/path/to/Windows Kits/10"             # 全部
python3 driver/build.py --wdk "/path/to/Windows Kits/10" op8gov      # 只编译一支
python3 driver/build.py --compare op8gov driver/build/op8gov.sys     # 与记录的版本比较
```

- 需要 clang、lld-link，以及 26100 的 WDK 头文件和库；所需目录见 `build.py` 开头。
- 要在不区分大小写的文件系统上编译。
- op8dxv 是 ARM64X，需要较新的 LLD（日用版用 23.1.5），用 `--lldx` 指定。
- 要得到“相同”的结果，编译器须为 Apple clang 21.0.0，链接器为 LLD 18.1.3。其他版本编出来的代码等价，但字节不同。
- 产物没有签名。请用自己的测试证书签名，并开启测试签名。
- 各目录里原有的 `.vcxproj` 仍可用于 Visual Studio，但日用文件不是用它们编译的。

## 服务设置

| 服务 | 启动方式 | 安装与设置 |
| --- | --- | --- |
| op8pep | 开机（0），`Group=Base` | INF，`ACPI\QCOM2519`；`Parameters\RpmhVote=1` |
| op8pil | 系统（1） | 根设备 `ROOT\OP8PIL`；`Parameters\Pas09Region`、`Pas13Region` 由安装环境写入 |
| op8dpp | 系统（1） | 传统服务 |
| op8qrtr | 系统（1） | 依赖 qcsmmu；提早启动可让声音和传感器各早十多秒可用；`NativeLaunch=1` 时由它依序加载 op8slpi、op8adsp |
| op8slpi、op8adsp | 手动（3） | `Mode=6`；`Mode=3`、`VoiceArm=2` |
| op8mdm | 手动（3） | INF，`PCI\VEN_17CB&DEV_0306`；`Device Parameters\ReadyWait=0` |
| op8dp | 自动（2） | 传统服务；`Tell=1` |
| op8gov | 自动（2） | `Parameters`：`Mask=7`、`PeriodMs=40`、`MarginPct=125`、`DownHold=3`、`CoolDeciC=650`、`HotDeciC=700`、`GuardDeciC=750`、`StepMs=50`、`StepDeciC=15` |
| op8venus | 自动（2） | 传统服务；开发机上的服务名是 `op8vdec`；`Parameters\Trace=0` |
| op8audio、op8sens、op8dpport | 手动（3） | INF；根设备 `ROOT\OP8AUDIO`、`ROOT\OP8SENS`、`ROOT\OP8DPPORT` |
| Op8Bt、op8charge、PonWake、Sy771 | 手动（3） | INF；`ACPI\OPN0639`、`OPN0B08`、`OPN0B09`、`OPN0771` |
| Op8SmmuTrace | 手动（3） | 扩展 INF，`ACPI\OPN0F51` 的下层过滤 |
| Op8PepPass | 开机（0） | GPU0 的过滤驱动；开发机上的服务名是 `IntrTrace` |
| op8usb | 手动（3） | 由 `usb/usb-start.ps1` 先以 `Mode=2`、再以 `Mode=6` 启动 |
| op8pd | 不安装 | 由 op8dp 取代。`C:\op8\nodp` 让 `usb/usb-start.ps1` 跳过它 |
| op8wd | 手动（3） | 登录前由计划任务启动；`ThresholdMs=8000`、`StormPer100ms=5000` |

自行准备的文件（都不在仓库里，也不要提交）：`C:\op8\adsp\`、`C:\op8\slpi\` 下本机的 DSP 固件与配置，`System32\drivers\op8venus\venus-in2010.mbn`（本机的视频固件）。op8mdm 直接只读读取手机自己的 `modem_a` 与 `mdm1m9kefs1`–`3` 分区。

## 代码规范

- 每个 `X.c` 配一个 `X.h`，只放别的文件要用的声明。只有 `X.c` 自己用的常量和类型放在 `X_internal.h`，纯寄存器表放在 `X_regs.h`；没有别的文件用到它时，两者合并为 `X.h`。
- 函数名说明它做什么：Windows 部分用 `ReadReg`、`SaveValue` 这样的大写开头写法，移植自 XNU 和与系统无关的部分用小写加下划线。
- 排版由 [`.clang-format`](.clang-format) 决定，改完运行 `clang-format -i 文件`。`.clang-format-ignore` 里的数据表不重排。
- 注释写原因、硬件的要求和来源，不写修改历史。

## 阅读注释

- `sub_…` 指被对照的高通驱动或 QHEE 里的函数，`文件:行号` 指 Linux 驱动的源码位置。
- 这些是单一机型的板级驱动：地址、中断和时钟都按 IN2010 写死。在别的手机上加载可能直接死机。

## 许可

- 默认 [MIT](../LICENSE)，以每个文件的 SPDX 行为准。
- [adsp](adsp/NOTICE.md)、[slpi](slpi/NOTICE.md)、[modem](modem/NOTICE.md) 的一部分与 `qrtr/hk_qrtr_wire.h` 移植自 instantnoodle-xnu，为 APSL-2.0。
- [video/op8venus](video/op8venus/NOTICE.md) 的缓冲计算和封包格式来自 Linux 的 venus 驱动，为 GPL-2.0-only；接口头文件 `op8venus_ioctl.h` 与 op8dxv 是 MIT。
