# op8slpi：传感器 DSP

日用系统的 SLPI 驱动。它启动传感器 DSP，建立 GLINK、QRTR 和 FastRPC，向 DSP 提供 registry 文件，订阅传感器，再把样本交给 [op8sens](../sensors/)。

| 文件 | 内容 |
| --- | --- |
| `op8slpi.c` | 入口、只读检查、日志 |
| `boot.inc` | 加载固件、TrustZone 验证、启动 |
| `el2.inc` | 固件在 EL2 时，验证成功后的启动步骤 |
| `route.inc` | FastRPC 的 SMMU 路由：EL1 自己建立，EL2 只检查固件建好的 |
| `glink.inc`、`als.inc` | 传输、FastRPC 文件服务、传感器订阅 |
| `see-motion.h` | SEE 客户端：加速度、接近、陀螺仪、磁场。不操作硬件 |
| `xnu/` | 来自 instantnoodle-xnu 的协议头文件 |

来源与许可见 [NOTICE.md](NOTICE.md)，以 APSL-2.0 为主。

## 使用

- 构建：`python3 driver/build.py --wdk … op8slpi`。
- 服务键的 `Mode`：0 只读检查；1 启动；2 启动并连上 FastRPC；6 日用模式，持续提供传感器数据。其余是诊断用；Mode 3 会向 AOP 发送下面提到的消息，不要使用。
- 日用系统由 [op8qrtr](../qrtr/) 在开机时加载它，先于 op8adsp。
- 自行准备 `C:\op8\slpi\`：本机的 `slpi.mdt` 与 `slpi.bNN`，以及传感器 registry 打包文件 `slpi-registry.pack`。后者含有出厂校准，请不要公开。
- 不要向 AOP 发送 `load_state slpi on`。在 EL1 的测试中它让系统崩溃。

## 待机时的唤醒

2026-12-15 起，没有数据时轮询会放慢。连同 [Op8Bt](../bluetooth/) 的同类改动，亮屏闲置时系统的唤醒从每秒 2004 次降到 452 次。

## 在电脑上测试

从仓库根目录执行：

```sh
cc -std=c11 -Idriver/slpi/xnu driver/slpi/check_motion.c -o /tmp/op8-check-motion
/tmp/op8-check-motion
```

检查包括：发现传感器之前不发请求、请求编号的选择、过短输入的处理。
