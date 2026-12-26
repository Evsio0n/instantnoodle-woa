# common：驱动之间共用的部分

两支以上驱动都要用的代码和接口。这里没有可以单独加载的驱动，各驱动用 `#include "common/…"` 引用。

| 文件 | 谁使用 | 内容 |
| --- | --- | --- |
| [audio_shared.h](audio_shared.h) | op8audio、op8adsp | 播放和录音的共享缓冲区 |
| [voice.h](voice.h) | op8mdm、op8adsp | 通话声音的接通 |
| [sensor_sample.h](sensor_sample.h) | op8slpi、op8sens | 传感器样本 |
| [venus_ioctl.h](venus_ioctl.h) | op8venus、op8dxv | 视频解码的请求格式 |
| [cpu_demand.h](cpu_demand.h)、[cpu_limit.h](cpu_limit.h) | op8pep、op8gov | Windows 要求的 CPU 档位；温度允许的上限 |
| [qrtr_api.h](qrtr_api.h)、[qrtr_client.c](qrtr_client.c) | op8qrtr、op8slpi、op8adsp | 连接 QRTR 服务目录 |
| [qrtr_wire.c](qrtr_wire.c) | 同上 | QRTR 封包的解码 |
| [route.c](route.c) | op8slpi、op8adsp、op8pil | 只读检查固件建立的 SMMU 路由 |
| [watchdog.c](watchdog.c) | op8slpi、op8adsp、op8pil、op8pep | APSS 看门狗：只有启动它的驱动能关掉它 |

`qrtr_wire.*` 为 APSL-2.0，其余为 MIT，见 [NOTICE.md](NOTICE.md)。
