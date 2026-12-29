# op8venus：视频硬件解码

op8venus 是 SM8250 Venus 解码器的内核驱动，供 [op8dxv](../op8dxv/) 使用，一次一个会话。它轮询 HFI 队列，不接管硬件中断。

- **状态**：[IN2010 配置](../../../profiles/kona/README.md) 在真机临时启动中验证过。下方命令用于基础配置。
- **安装**：传统服务 `op8vdec`，自动启动（2），`Parameters\Trace=0`。ACPI、EL2、op8pil 和固件要求见[安装](../README.md#安装)。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8venus`

## 服务与状态

服务名为 `op8vdec`，`Start=2`。驱动加载时创建设备 `\\.\Op8Venus`，到 `OPEN` 才启动固件。注册表值均位于 `HKLM\SYSTEM\CurrentControlSet\Services\op8vdec\Parameters`。

| 值 | 用途 |
| --- | --- |
| `Trace` | 唯一的输入，DWORD。每次启动解码线程时读取，日常为 0，缺省也为 0 |
| `ResultBytes` | 加载时写入的 DWORD，表示一份记录的字节数 |
| `Progress`、`Partial` | 仅在 `Trace=1` 时于关键阶段写入阶段号和当前二进制记录，并刷新注册表 |
| `Result` | 仅在 `Trace=1` 时于线程结束前写入最终记录并刷新注册表 |

[venus_result.h](src/venus_result.h) 定义版本 7 的记录，含保留字段，共 15,728 字节。关闭跟踪不会清除已有记录。

控制器启动时，`CtrlStatus` 一变成非零就结束等待（同 Linux `venus_boot_core`）。只有位 7 至 1 全为 0 才设置 `F_CTRL_OK` 并进入 HFI 初始化。错误字段非零或 1 秒内仍为 0 时，`OPEN` 返回 `STATUS_DEVICE_NOT_READY`。跟踪记录保留原始状态，`F_CTRL_ERR4` 仅表示错误掩码运算结果为 4。

## 请求与数据流

- [common/venus_ioctl.h](../../common/venus_ioctl.h) 定义接口。调用方以读写权限打开设备，保留字段填零。`OPEN` 接受宽 128 至 4096、高 128 至 2304 的图像。VP9 宽高须为偶数，H.264 与 HEVC 的编码尺寸分别是 16 和 8 的倍数。返回值给出单次输入上限和启动耗时。
- [op8venus.c](src/op8venus.c) 串行处理请求。一个文件对象拥有解码器，`DECODE` 等待本次结果。`CLOSE` 或文件清理等候线程退出。
- [platform.c](src/platform.c) 检查供电与时钟，通过 qcsmmu 为队列、会话缓冲和输出画面建立映射，通过 op8pil 启停固件。若固件关停失败，驱动保留映射，拒绝再开会话。
- [session.c](src/session.c) 按 [bufsize.c](src/core/bufsize.c) 计算的大小分配缓冲。H.264 与 HEVC 每次提交一个 Annex B 访问单元，按解码顺序输出。VP9 每次一帧，隐藏帧可通过 `ShowSlot` 追加显示请求。返回线性 NV12，按 `OutPitch` 跨行，只复制每行有效字节。
- [hfi.c](src/hfi.c) 轮询消息、处理事件与超时。[hfi_pkt.c](src/core/hfi_pkt.c) 组装命令，[hfi_queue.c](src/core/hfi_queue.c) 管理三个共享环形队列。共用类型见 [venus.h](src/venus.h)，各文件的函数声明见 [op8venus.h](src/op8venus.h)、[platform.h](src/platform.h)、[hfi.h](src/hfi.h) 和 [session.h](src/session.h)。

## 在 Apple Silicon Mac 上测试

从仓库根目录运行。需要 clang 和带 libvpx 的 FFmpeg。下例生成 60 个独立封包，测试会另行生成 H.264 与 HEVC 输入。

```sh
cd drivers/video/op8venus
out=$(mktemp -d)
clang -O1 -Wall -Wextra -fsanitize=address,undefined -Isrc -I../.. tests/test_sim.c src/hfi.c src/session.c \
  src/core/bufsize.c src/core/hfi_pkt.c src/core/hfi_queue.c -o "$out/test_sim"
ffmpeg -loglevel error -f lavfi -i testsrc2=size=176x144:rate=30 -frames:v 60 -c:v libvpx-vp9 -lag-in-frames 0 -f ivf "$out/stream.ivf"
(cd "$out" && mkdir sim && ./test_sim stream.ivf)
```

`test_sim` 用虚拟时钟和模拟固件检查 HFI 命令、队列、缓冲、NV12 复制、错误返回和关闭流程。它不解码压缩数据。使用自己的 VP9 profile 0 IVF 文件时，每包一帧，40 至 4096 包，文件不超过 64 MiB。`sim/` 存在时会写入布局和各场景的最后一份结果。

许可为 [GPL-2.0-only](NOTICE.md)，共享接口头文件为 MIT。
