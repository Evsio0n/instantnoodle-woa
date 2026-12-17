# op8qrtr

传感器 DSP（SLPI）与音频 DSP（ADSP）都通过各自 GLINK 链路上的 `IPCRTR` 通道广播 QRTR 服务。op8qrtr 为两者维护一份服务目录，并负责开机时的启动顺序。

| 文件 | 内容 |
| --- | --- |
| `op8qrtr.c` | 驱动本体：目录、启动线程、状态回写 |
| `api.h`、`client.h` | op8slpi、op8adsp 使用的内核接口 |
| `directory.h` | 服务目录的数据结构 |
| `hk_qrtr_wire.h` | QRTR 封包格式，移植自 instantnoodle-xnu，见 [NOTICE.md](NOTICE.md) |

GLINK 的 FIFO 和 credit 仍由各 DSP 的驱动自己处理，op8qrtr 不碰硬件。

## 开机顺序

`NativeLaunch=1` 时：

1. 等 apps SMMU 的设备接口出现（最多 90 秒）。
2. 加载 op8slpi，等它报告就绪（最多 90 秒）。
3. 加载 op8adsp。

存在 `C:\op8\noslpi` 或 `C:\op8\noadsp` 文件时跳过对应的 DSP。每一步的时间和返回值写在服务键里：`SmmuReadyMs`、`SlpiStartMs`、`SlpiLoadStatus`、`SlpiHandoffMs`、`AdspStartMs`、`AdspLoadStatus`、`LaunchStatus`。

`NativeLaunch` 不存在或为 0 时只提供目录，不启动 DSP。
