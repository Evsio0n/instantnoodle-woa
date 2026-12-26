# op8slpi：传感器 DSP

op8slpi 启动传感器 DSP（SLPI），向固件提供传感器 registry 文件，并把样本通过 `\Callback\Op8Sensors` 交给 [op8sens](../op8sens/)。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：传统服务，`Start=3`、`Mode=6`，由 [op8qrtr](../../platform/op8qrtr/) 加载。需要本机的 DSP 固件和 registry 文件包。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8slpi`

它不枚举 HID 设备。卸载时停止工作线程和看门狗线程，保留 DSP、供电请求和映射；再次启动需要先重启手机。

## 启动条件

- 服务键为 `HKLM\SYSTEM\CurrentControlSet\Services\op8slpi`。设置 `Start=3` 和 `Mode=6`（REG_DWORD），无需其他配置。缺少 `Mode` 或值不为 6 时，入口返回 `STATUS_INVALID_PARAMETER`。
- 开机时由 [op8qrtr](../../platform/op8qrtr/) 通过 `ZwLoadDriver` 加载。构建时指定 `OP8_QRTR_EDGE=QrSlpi`。阶段 21 通知路由驱动可以继续加载 op8adsp，此时传感器订阅尚未完成。
- 在 `C:\op8\slpi\` 准备本机的 `slpi.mdt`、`slpi.bNN` 和 `slpi-registry.pack`。文件包须符合 [清单](src/core/config_manifest.h) 中的路径、顺序和偏移，共 315976 字节。驱动只检查包长和访问范围。文件包可能含有本机校准数据，请勿公开。

## 从固件到样本

1. 检查预留内存和空的 APSS–SLPI 分区。通过 RPMh 请求电源，调用 TrustZone PAS 12 加载和验证固件。验证前在 TCSR 互斥锁保护下向 SMEM 项 130 写入 35 个板级配置字。不向 AOP 发送 `load_state`。
2. 日用固件在 EL2 运行。ACPI 表 `QHE2` 校验通过且 `CurrentEL=0x8` 时，驱动检查固件的 SMMU 路由，启动或加入 APSS 看门狗，配置时钟，调用 `restore_sec_cfg` 并释放复位。其他情况走 EL1 路径，由 Qualcomm 虚拟机监控器完成验证后的启动。FastRPC 流 `0x541` 在 EL2 只检查路由，在 EL1 由驱动分配路由。
3. 等待 SMP2P 的 `slave-kernel` 发出 READY。通过 GLINK 打开 IPCRTR 和 FastRPC 通道，连接 SensorsPD。固件用 `apps_std` 读取包内文件，在内存中生成 registry。会话结束后不写回磁盘。
4. 通过 QRTR 服务 400 发现传感器。检测到 registry 写入且文件服务安静 4 秒后重新查询，随后读取四组配置并查询依赖项和属性。加速度、陀螺仪、磁场请求 10 Hz，接近传感器按变化上报，光照按 `wise_light` 公布的能力选择模式。
5. 在 PASSIVE_LEVEL 同步发布 [OP8_SAMPLE](../../common/sensor_sample.h)。op8sens 目前只为加速度、光照、陀螺仪和接近传感器提交 HID 报告。收到首个光照样本后释放启动时申请的定时器精度，空闲轮询等待 20 ms。SEE 客户端换代时重新申请。

## 日志和状态

主日志为 `C:\op8\op8slpi.log`。EL2 还写入 `C:\op8\op8slpi-el2.log` 和看门狗日志 `C:\op8\op8slpi-wd.log`。日志记录前 40 个成功发送的 GLINK 帧，保留原有的 `stage NN` 和 `see: late inventory` 格式。开头的 `mode 1` 和计时行的 `after load_state` 是兼容旧日志的标签。

| 服务键中的值 | 含义 |
| --- | --- |
| `Stage`、`Err`、`SlpiState` | 最后记录的阶段、错误码、READY 等待结束时的 DSP 状态。18 表示 PAS 验证通过，19 表示 READY，26 表示收到 attach 回复，30 表示首个光照样本 |
| `AccelEvents` | 退出采样循环时写入本次运行累计发布的加速度样本数（REG_DWORD）。跨缓冲区重用和 SEE 换代累计，不代表 HID 接收数 |
| `QheCurrentEl`、`El2Path`、`El2Step`、`El2Fail` | 固件执行级别、路径选择和 EL2 启动进度 |
| `QrtrConnectStatus`、`QrtrSeeGeneration`、`QrtrSeeReceipt` | QRTR 连接结果、客户端代数和加速度发布记录。回调没有接收方确认机制 |
| `QrtrRebindRequest`、`QrtrRebindAck`、`QrtrRebindStatus`、`QrtrRebindReceipt` | 运行期间的 SEE 重新绑定请求和处理记录。加载时清零请求号，工作线程每秒检查新请求 |
| `SteadyIdleUs`、`SteadyEntries` | 空闲等待时间和进入稳态的次数 |

EL2 路径下，若无法创建或打开看门狗同步事件，或 5 秒内未取得事件，驱动跳过看门狗启动和 SLPI 复位释放，仍按原流程等待 READY。若创建或打开 `\Callback\Op8Sensors` 失败，工作线程停在阶段 22，`Err` 记录该次调用的 NTSTATUS，不进入采样循环。阶段 21 的通知已经发出。

部分值仅在到达相应阶段时写入，可能保留上次启动的记录。阶段 30 不能证明所有传感器均已上报。

## 源码与构建

| 文件 | 职责 |
| --- | --- |
| [op8slpi.c](src/op8slpi.c) | 服务入口、线程、日志和状态写入 |
| [boot.c](src/boot.c)、[el2.c](src/el2.c)、[route.c](src/route.c) | 固件和电源、EL2 启动、FastRPC 路由 |
| [glink.c](src/glink.c)、[service.c](src/service.c) | SMEM 收发、FastRPC 回调、轮询和样本发布 |
| [src/core/see_motion.c](src/core/see_motion.c) | 四类运动及接近传感器的请求与事件解析 |
| [core/](src/core/) | SMEM、板级配置、GLINK 协议、FastRPC 编码、文件服务、SEE 发现及光照解码 |

从仓库根目录用 Windows 11 WDK 编译检查。来源与许可见 [NOTICE.md](NOTICE.md)。

```sh
python3 tools/build.py --wdk "$WDK" --check op8slpi
```

在 macOS 上用 Clang 检查发现前不发请求、加速度和接近请求的事务号以及过短的输入。该测试不访问硬件。

```sh
cd drivers/sensors/op8slpi
clang -std=c11 -Wall -Wextra -Werror -Isrc tests/test_motion.c src/core/see_motion.c \
  src/core/registry_read.c src/core/see_light.c -o ./op8-check-motion
./op8-check-motion
```
