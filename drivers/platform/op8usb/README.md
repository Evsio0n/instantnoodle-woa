# op8usb：USB 主机

op8usb 为 USB 主机准备 SMMU 路由和 Type-C 端口。Windows 的 USB 角色切换驱动（URS）管理 DWC3 控制器，PM8150B 的 Type-C 硬件负责 VBUS 供电；op8usb 不读写 DWC3 寄存器，也不直接开关 VBUS。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：传统服务，手动启动（3），由计划任务 `OP8UsbStart` 运行 [usb-start.ps1](usb-start.ps1)。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8usb`

## EL2 下的路由

固件在 EL2 下已经为 stream 0 建了路由（[Op8Pkg](../../../firmware/Op8Pkg/README.md) 的 `QHEE_EL2_HOST_STREAMS`；开发机上 `SmmuHit` 为 108），所以日用系统的 Mode 2 只是确认这一项，不写 SMMU。两种模式都检查 `IDR0[7:0]` 报告的全部流匹配组（开发机上为 150 组），记录首个匹配项。新建路由时也检查全部组。

## 开机顺序

`op8usb` 是手动启动的传统驱动服务（`Start=3`）。计划任务 `OP8UsbStart` 通过 [usb-start.ps1](usb-start.ps1) 分两次加载驱动，每次加载只执行一个操作。

1. 脚本等待 URS 就绪，在与 DSP 共用的锁内启动 **Mode 2**。已有条目覆盖 stream 0 时沿用该条目。否则，驱动在电源和时钟就绪时尝试分配空闲槽，从 62 到 57 依次查找空闲的 context bank，为该流设置旁路。脚本读取 `Err` 和 `Routed`，只有 `Routed=1` 才继续。
2. 脚本重启 URS 切到主机模式，等待主机控制器和根集线器出现，调整空闲电源设置。控制器随时可能发起 DMA，因此停止服务时仍保留路由。
3. 脚本停止服务，清除 `Routed`，再以 **Mode 6** 启动。驱动通过 SPMI 配置 PM8150B，暂停 Type-C 状态机 50 毫秒后按设定重启，最多等待 3 秒来观察接入状态。脚本读取 `Err` 后停止服务。日用系统有 `C:\op8\nodp`，跳过已被取代的 `op8pdk`；外接显示器由 [op8dp](../../display/op8dp/README.md) 负责。

## 注册表与日志

[op8usb.c](src/op8usb.c) 从 `HKLM\SYSTEM\CurrentControlSet\Services\op8usb` 读取 DWORD，并把结果写回同一项。

| 值 | 含义 |
| --- | --- |
| `Mode` | 脚本写入 2 或 6。缺少此值或值不受支持时，驱动拒绝加载 |
| `TypecMode` | Mode 6 使用低 5 位设置 `MODE_CFG`，默认 `0x10`，双角色、优先受电（Try.SNK） |
| `VconnHw` | 默认 0，由软件控制并关闭 VCONN。设为 1 时交给 Type-C 硬件控制 |
| `SmmuHit` | 首个匹配项的下标，`0xffffffff` 表示未匹配，`0xfffffffe` 表示 `IDR0` 全为 1，跳过扫描 |
| `Routed` | 仅 Mode 2 写入。1 表示已有匹配项或已执行路由写入，0 表示失败 |
| `Err` | 0 表示操作返回成功。Mode 2 的 11 表示电源或时钟检查未通过，4 表示路由创建失败。Mode 6 的 30 表示缺少所需通道，31 表示读取或停用 `MODE_CFG` 失败，32 表示恢复配置失败，33 和 34 分别表示 `VCONN` 和 `EXIT_STATE` 配置失败 |

两种模式都记录 GCC 和 SMMU 状态。新建路由时另写 `UsbSlot` 和 `UsbBank`。Mode 6 还记录 `TcMisc`、`TcSrc` 和 `OtgCmd`。配置时先读原值，写后回读核对。读取原值和写入核对各最多尝试三次，失败则停止配置。等待接入超时不算错误。

每次加载都会尝试覆盖 `C:\op8\op8usb.log`。若能映射 ACPI `OP8H` 指向的 UEFI 标记区，驱动也会从偏移 `0xF000` 处重写 `OP8USB01` 日志。Mode 6 会覆盖 Mode 2 的日志。
