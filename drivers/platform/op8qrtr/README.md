# op8qrtr：两个 DSP 的服务目录

op8qrtr 为传感器 DSP（SLPI）和音频 DSP（ADSP）各维护一份 QRTR 服务目录，并按顺序加载两个驱动。它不访问硬件；GLINK 的收发由两个 DSP 驱动各自处理。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：传统服务，随系统启动（1），依赖 qcsmmu，`NativeLaunch=1`。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8qrtr`

## 开机顺序

日用配置为服务 `op8qrtr`、`Start=1`（随系统启动）、`NativeLaunch=1`（REG_DWORD）。改为自动启动（2）也能工作，但声音和传感器会晚十多秒可用。服务键位于 `HKLM\SYSTEM\CurrentControlSet\Services\op8qrtr`。省略 `NativeLaunch` 或设为 0 时只提供目录。非零值启动一个系统线程，依次执行以下步骤。

1. 等待 AppsSmmu 设备接口出现，最多 90 秒。已存在的接口也算就绪。
2. 检查 `C:\op8\noslpi` 和 `C:\op8\noadsp`。存在的文件会跳过对应驱动的整个步骤，包括等待。文件或目录不存在（`STATUS_OBJECT_NAME_NOT_FOUND` 或 `STATUS_OBJECT_PATH_NOT_FOUND`）均按未设置处理，其他查询错误会中止启动。
3. 加载 op8slpi，等待它在阶段 21 调用 `slpi_ready`，最多 90 秒。此时 GLINK 描述符和发送缓冲区已通过检查，传感器数据流可能还未开始。
4. 加载 op8adsp。加载调用返回后线程结束，不等待音频服务就绪。

驱动已加载（`STATUS_IMAGE_ALREADY_LOADED`）时继续执行。等待超时、等待期间收到卸载停止信号或加载失败时，线程结束，后续步骤不再执行。

## 服务键中的记录

| 值 | 类型 | 含义 |
| --- | --- | --- |
| `RouterStartMs`、`SmmuReadyMs` | REG_QWORD | 路由驱动初始化、线程等到 AppsSmmu 接口 |
| `SlpiStartMs`、`SlpiHandoffMs`、`AdspStartMs` | REG_QWORD | 开始加载 SLPI、收到 SLPI 就绪通知、开始加载 ADSP |
| `DispatchFinishedMs` | REG_QWORD | 启动线程记录最终状态的时间 |
| `SlpiLoadStatus`、`AdspLoadStatus` | REG_DWORD | 各次 `ZwLoadDriver` 的原始 NTSTATUS |
| `LaunchStatus` | REG_DWORD | 启动线程的最终 NTSTATUS，包括超时或取消 |
| `InterfaceVersion` | REG_DWORD | 内核接口版本，当前为 1 |
| `SlpiDirectory`、`AdspDirectory` | REG_BINARY | 各自的 `EDGE` 快照，包括目录、连接令牌、端口绑定及计数 |

时间取自 `KeQueryInterruptTime`，单位为毫秒。写入 `RouterStartMs` 前先删除其余五个时间值，即使只提供目录也会清理。值原本不存在时继续，其他删除错误会使驱动加载失败。只有执行到相应步骤才写入新时间。加载和启动状态（REG_DWORD）仍可能保留上次启动的记录，读取时应核对相应时间。

## 内核接口与源码

两个驱动通过 `\Device\Op8Qrtr` 的内部请求 `OP8_QRTR_QUERY` 获取回调表。每条链路同时只接受一个连接，最多保存 64 个服务端点和一个客户端绑定。断开时清空该链路的目录。

| 文件 | 职责 |
| --- | --- |
| [op8qrtr.c](src/op8qrtr.c) | 设备请求、回调、互斥保护、注册表快照与启动线程 |
| [common/qrtr_api.h](../../common/qrtr_api.h) | 提供方和两个 DSP 驱动共用的版本、结构和回调表 |
| [common/qrtr_client.c](../../common/qrtr_client.c)、[common/qrtr_client.h](../../common/qrtr_client.h) | 连接和断开。按 `OP8_QRTR_EDGE` 分别编译到 op8slpi（`QrSlpi`）和 op8adsp（`QrAdsp`） |
| [directory.c](src/core/directory.c)、[directory.h](src/core/directory.h) | op8qrtr 按节点和端口更新目录，按地址或服务和实例查找端点 |
| [common/qrtr_wire.c](../../common/qrtr_wire.c)、[common/qrtr_wire.h](../../common/qrtr_wire.h) | op8qrtr 解码完整报文，op8adsp 还直接读取控制消息和小端字段。移植来源见 [NOTICE.md](../../common/NOTICE.md) |
