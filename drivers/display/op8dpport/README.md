# 一加 8 的 USB-C 与 DisplayPort

外屏由 [op8dp](../op8dp/README.md) 负责。本目录的 op8dpport 是它向显卡驱动报告热插拔的接口，日用系统一直在用；op8pd 是较早的做法，只能协商和发出热插拔，不能出图，已不再使用，留作参考。**op8pd 与 op8dp 不能同时运行。**

## op8pd.sys（服务 op8pdk，已被取代）

[usb-start.ps1](../../platform/op8usb/usb-start.ps1) 在 USB 主机初始化后启动 `op8pdk`。存在 `C:\op8\nodp` 时，脚本跳过这一步。脚本仍写入 `Mode=10`，驱动加载后直接运行这一条路径，不读取 `Mode`、`NoNotify` 或其他配置值。

手机作为受电方时，驱动不发起 PD 协商。手机供电时，常驻线程轮询 PM8150B 的 Type-C 状态，确认接入 Rd 设备后，以 PD 2.0 提供一个固定的 5 V / 900 mA 电源选项。启动时已接入的设备可能已停止等待，线程会把 Type-C 端口断开 1.5 秒再重连。

转接器报告 DisplayPort SVID `0xff01` 后，线程检查第一个模式，按 C、E、D 的顺序选择引脚分配。配置成功后，FSA4480 按 CC 方向把 SBU 接到 AUX。热插拔要求固件提供 `GPU0.OPDN(event, cc, pin)`，由 ACPI 通知 qcdx。HPD 拉高、IRQ 和拉低分别对应 `0x92`、`0x94`、`0x95`。

FSA4480 与 [op8adsp](../../audio/op8adsp/README.md) 控制的扬声器功放共用 SE15。两支驱动没有共用的总线锁，同时访问可能互相干扰。

线程只在映射成功后注册蓝屏时关闭 VCONN 的回调，退出时仅注销已注册的回调。接入检查的两次 `SRC_STATUS` 读取中任一次返回 `0xee` 都会放弃本轮判断。每次 HPD 通知最多尝试三次，失败后间隔 20 ms 重试。通知失败不撤销 DP 配置。

日志追加到 `C:\op8\op8pdk.log`。驱动在 `HKLM\SYSTEM\CurrentControlSet\Services\op8pdk` 下写入以下 DWORD。各值按事件更新，拔出时不会清空转接器标识和配置。

| 值 | 含义 |
| --- | --- |
| `Err` | 线程检查回调注册结果后写入，随后按接入、协商和 HPD 事件更新。0 表示成功，80–90 见下表 |
| `AdapterVid`、`AdapterPid` | Discover Identity 返回的厂商和产品 ID |
| `DpConfigured` | DP Configure 获得确认且开关回读通过后记录的配置字 |
| `DpActive` | 配置和路由成功时写 1，退出活动状态时写 0 |
| `Hpd` | 已处理的 HPD 电平。需要 ACPI 通知时，仅在调用成功后更新，不代表外屏已出图 |

| Err | 含义 |
| --- | --- |
| 80 / 81 | 未检测到手机作为供电方的连接 / 未收到 Request |
| 82 / 83 | 未发现 DP SVID / 没有可用的第一个 DP 模式描述 |
| 84 / 85 | 无可选引脚分配 / Enter Mode 未获确认 |
| 86 / 87 | DP Configure 未获确认 / FSA4480 路由失败 |
| 88 | HPD 通知三次均失败。后续通知成功时清除 |
| 89 | 蓝屏回调不可用（通道、映射或注册失败），线程继续运行 |
| 90 | 接入检查读取 `SRC_STATUS` 失败，稍后重新检查 |

## op8dpport.sys

[op8dpport.inf](op8dpport.inf) 安装 KMDF 根设备 `ROOT\OP8DPPORT`，启动类型为手动（3）。它向 qcdx 提供端口 0 的连接器接口，不操作 PD 硬件。它提供接收状态和请求重新同步的内核回调（[portbus.h](src/portbus.h)），op8dp 经过它们报告热插拔，并在设备注册表项中写入 `Op8DpSnapshotV1`。

## 源码

| 文件 | 职责 |
| --- | --- |
| [op8pd.c](../../../experimental/op8pd/src/op8pd.c)、[op8pd.h](../../../experimental/op8pd/src/op8pd.h) | 入口、卸载、启动时的寄存器记录、日志和服务状态 |
| [spmi.c](../../../experimental/op8pd/src/spmi.c)、[pdphy.c](../../../experimental/op8pd/src/pdphy.c) | SPMI 通道与映射、PD PHY 收发、消息解码 |
| [keeper.c](../../../experimental/op8pd/src/keeper.c) | 连接检测、协商、热插拔和退出清理 |
| [fsa.c](../../../experimental/op8pd/src/fsa.c)、[acpi.c](../../../experimental/op8pd/src/acpi.c) | SE15 上的 FSA4480 开关、GPU0 通知 |
| [op8dpport.c](src/op8dpport.c)、[op8dpnative.c](src/op8dpnative.c) | KMDF 设备、事件队列和 qcdx 接口的引用计数与回调 |
| [portbus.c](src/portbus.c)、[portbus.h](src/portbus.h) | 命名回调对象的句柄和引用管理 |
