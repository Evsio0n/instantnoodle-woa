# op8mdm：蜂窝数据机（Snapdragon X55）

op8mdm 启动外置的 SDX55 数据机，并把它变成 Windows 自己的蜂窝接口。上网、信号、短信都由 Windows 的“设置”和系统服务处理；打电话和 Wi-Fi 通话各有一个配套程序，见 [apps](../../../apps/README.md)。

- **状态**：日用系统在用，**不支持紧急呼叫**。本目录编出的文件还没有在手机上运行过，见[构建与测试](#构建与测试)。
- **安装**：[op8mdm.inf](op8mdm.inf)，`PCI\VEN_17CB&DEV_0306`，手动启动（3），设备参数 `ReadyWait=0`。固件从手机自己的分区只读读取。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8mdm`

**只适用于 IN2010。** 引脚、时钟、PCIe 端口和分区名都按这台手机写死。

## 有什么，缺什么

| 功能 | 状态 |
| --- | --- |
| 上网 | 有。经 MbbCx 与 NetAdapterCx 接入 Windows。不支持只有 IPv6 的网络 |
| 双卡 | 有。两张卡同时待机，各有一个 Windows 蜂窝接口（第二个由 [Wi-Fi 通话服务](../../../apps/wifi-calling/)建立） |
| 短信 | 有。Windows 的短信接口，两张卡都可以收发 |
| 通话（VoLTE） | 有。拨出、接听、挂断、按键音、免提。声音由音频 DSP 直接与数据机交换，见 [op8adsp](../../audio/op8adsp/README.md#通话的声音) |
| Wi-Fi 通话 | 有。一张卡实测能拨能接；另一张卡打开后没有建立隧道 |
| 定位（GNSS） | 有。Windows 的位置接口能收到卫星定位；窗边首次定位约 40 秒。没有户外与移动中的测试，没有辅助数据（XTRA） |
| 待机 | 屏幕关闭后数据机可以休息，来电会点亮屏幕 |
| 彩信、通话中在蜂窝与 Wi-Fi 之间切换 | 没有 |
| 5G | 数据机支持，但驱动只报告 LTE，所以 Windows 显示 LTE |
| 紧急呼叫 | **没有。** `mdm_dial_allowed` 会拒绝紧急号码。不要依赖这台设备求救 |
| 更新或停用驱动 | 数据机不能在运行中重新启动，换驱动后要重启 Windows |

## 需要的条件

1. **固件**：UEFI 要先打开 PCIe2 的连接，并在 EL2 下建立它的 SMMU 路由，见 [Op8ModemDxe](../../../firmware/Op8Pkg/Drivers/Op8ModemDxe/) 和 `QHEE_EL2_HOST_STREAMS`。驱动只检查路由，不写 SMMU；没有路由就不启动。
2. **数据机的固件**：直接从手机自己的 `modem_a` 分区读取，不需要复制文件。校准资料来自 `mdm1m9kefs1`–`3`。**这些分区一律只读打开**；数据机要求保存的 EFS 内容会被丢弃。
3. **通话**：要同时运行 [op8adsp](../../audio/op8adsp/)，并把它的 `VoiceArm` 设为 2。

## 目录

| 目录 | 内容 |
| --- | --- |
| [`core/`](src/core/) | 与 Windows 无关的部分：启动数据机（BHI、Sahara）、MHI、QRTR、QMI、TFTP、MBIM、通话、定位、PCIe 省电。可以在电脑上编译和测试 |
| [`core/`](src/core/) | 声明与接口。`mdm_X.h` 对应 `src/mdm_X.c`，各部分共用的在 `mdm.h` |
| [`windows/`](src/windows/) | Windows 部分：PCIe 设备、MbbCx 与 NetAdapterCx、第二张卡、定位、Wi-Fi 接入点查询、INF |
| [`tests/`](tests/) | 电脑上的测试 |

每个文件开头写了它做什么。给程序用的接口有两个：`\\.\Op8Phone`（通话）和 `\\.\Op8Wifi`（Wi-Fi 通话），请求代码在 [`src/windows/op8mdm.h`](src/windows/op8mdm.h)，数据格式在 [`src/core/mdm.h`](src/core/mdm.h)。

## 设置与记录

以下 DWORD 都在设备的 `Device Parameters`，日用时只设 `ReadyWait=0`，其余不存在。

| 值 | 作用 |
| --- | --- |
| `ReadyWait` | 开机时等数据机启动的秒数。0 表示不等，开机较快 |
| `Rest`、`Link`、`Cycle` | 数据机休息、PCIe 省电状态、启动后重新连接一次。默认打开。少了最后一步，数据机不会进入省电状态 |
| `SimSlot` | 指定上网用的卡。默认自动 |
| `ImsOff` | 1 表示不提供 IMS 数据服务，通话不可用 |
| `Watch`、`Voice`、`Quiet` | 只供测试，见 [`src/windows/op8mdm.c`](src/windows/op8mdm.c) 开头 |

驱动把 `Stage`、`Result`、`Route`、`Log`、`Heat` 写回同一个键。日志不含电话号码、卡号、短信内容、IP 地址或密钥；拨出的号码只留在内存里，用完即清除。

## 构建与测试

```sh
python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8mdm
sh drivers/modem/op8mdm/tests/run.sh                                        # 电脑上的测试
sh drivers/modem/op8mdm/tests/run.sh modem_a.img efs.img extracted-files    # 加上要读固件的三项
```

后三项需要你自己手机的 `modem_a` 副本，请不要提交到仓库。

**这份源码与手机上文件的关系：** 日用版本 1.3.38.0 另外编入三份清单，用来限定数据机诊断记录中哪些内容可以读取。清单由数据机固件生成，所以不放进仓库；没有它们时清单为空，诊断功能不会读出任何记录，其他功能不变。加上清单，整理后的源码曾编出与手机上逐字节相同的文件（除去签名与时间）。之后的审查又修正了三处小问题：同一个通知里带两条短信时，存不下的那条不再记为已收到，也不再多读数据机回应后面的内容；数据机索取编号为 0 的固件文件时一律拒绝；一处移位改用无符号数。因此现在的源码与手机上的文件不同，也没有在手机上运行过。

## 来源

见 [NOTICE.md](NOTICE.md)。
