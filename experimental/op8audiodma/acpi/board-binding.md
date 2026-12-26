# IN2010 音频 DMA 绑定

## 已运行的手机

Windows 的实际播放、录音后端使用 LPASS 音频 requester 的 stream ID **0x1801**，连接到基址 **0x15000000** 的 apps SMMU。OnePlus 板树的 `msm-audio-ion` 与 `msm-audio-ion-ar` 都列出该 stream（DT mask 0），Android 为其声明的 IOVA 池是 0x10000000 至 0x20000000（右端不含）。Android 的池范围不是 Windows HAL 已分配的地址。

2026-12-02 在运行中的手机上，通过 Windows 枚举 ACPI，返回 17 个签名，没有 IORT。PnP 过滤结果中只有音频端点 ROOT\\MEDIA\\0000，未发现 ARQ0 或参考机 ADCM。服务 op8adsp、op8audio 正在运行，两个服务映像的文件哈希与归档相符。开发驱动的服务键记录 Mode=3、Stage=27、Err=0、AudioSlot=83、AudioBank=60。更早的一轮短音日志记录 slot 84、bank 61。slot/bank 是那次运行的分配结果；稳定的板级身份是 SID 和目标 SMMU。两个方向共享该音频发起者。[现场回执](../../../docs/verification/audio-baseline/live-board.json) · [实测版本与对应启动固件](../../../docs/verification/audio-baseline/README.md)

## 三种离线表实际写了什么

| 输入来源 | 音频节点 | 有关映射：input → output | 能证明什么 |
| --- | --- | --- | --- |
| IN2010 原机 XBL DAL 模板（4,468 B） | 裸名 `ADSP` | `0x03030001 → 0x1801`，目标偏移 0x30 | 原机对实际 SID 的独立佐证；同一模板见于实验启动镜像的内嵌数据 |
| [固定版本的 Silicium Kona IORT](https://github.com/Project-Silicium/Silicium-ACPI/blob/2d465ad77c25de908f0ec7bdfcb57f865b61233c/Silicon/Qualcomm/Kona/IORT.aml) | `\_SB.ADSP.ADCM` | `0x07030000 → 0x1801`，另一输入映射至 0x0C26 | 可以提取 0x1801 并保留伴随映射；用作下面候选构建的输入 |
| WOA Kona MTP 参考 IORT | `\_SB.ADSP.SLM1.ADCM` | `0x07030000 → 0x1B21`，另有五项 | 参考板与本机的音频流并不相同 |

## 为公开版准备正向映射

公开版的 ACPI 请求者是 `\_SB.ARQ0`（硬件 ID `OPN0D01`）。[ASL](AudioRequester.asl)、[对应 KMDF 提供者](../src/op8audiodma.c)和 [ADSP 的 Windows DMA 客户端](../src/audio_dma.h)必须配套。离线工具从固定版本的 Silicium 表中拆出确切的 0x1801 映射，并把它描述成 ARQ0 的 single mapping，目标仍为同一 apps SMMU。将原 ADCM 的第二个映射留在原处，保留所有其他节点的偏移和字节。工具会拒绝不匹配的输入哈希、重复的 SID 所有者和覆盖既有输出文件。

```sh
python3 -B experimental/op8audiodma/acpi/build_board_iort.py /path/to/Silicium-Kona-IORT.aml audio-candidate.aml
python3 -B experimental/op8audiodma/acpi/verify_board_iort.py audio-candidate.aml
```

已验证离线结果为 5,024 字节、18 个节点，候选表 SHA-256 为 `bb63761b2f879697585cafdd85609368b1c23259ea29791d2735dfb02c9015f8`。这是基于参考表的候选，**不是从运行中的手机读出的表**。本次没有改变手机的固件、驱动或原来的音频路由。其余设备的表项虽然与输入相同，仍须由固件维护者核对它们是否适合这台 IN2010，特别是当前正在用的 UFS、GPU/显示和 Wi-Fi。

板级集成最终要证明：固件实际发布经本机审核的 IORT 并提供与之匹配的 ACPI 路径；设备启动时 ARQ0 是该 SID 的唯一所有者，旧音频后端已退出；Windows 给该 PDO 的 DMA adapter 分配逻辑地址；播放和录音的 common buffer 都有 DSP 完成回执，停止后资源正确交还。候选表通过结构校验不会自动打开 ASL 的 ADQF 开关。
