# op8adsp：音频 DSP

op8adsp 启动手机的音频 DSP（ADSP），并负责两颗扬声器功放和麦克风。它通过内核回调 `\Callback\Op8Audio` 为 [op8audio](../op8audio/) 提供声音：一路立体声播放和一路单声道主麦克风录音，都是 48 kHz、16 位 PCM。蜂窝通话和 Wi-Fi 通话的声音也由它接通。它没有用户态控制接口，不录制文件，也不支持 USB-C 音频。

- **状态**：日用系统在用。本目录编出的文件（整理后的音频部分加上通话部分）还没有在手机上运行过。
- **安装**：传统服务，`Start=3`、`Mode=3`、`VoiceArm=2`，由 [op8qrtr](../../platform/op8qrtr/) 加载。需要本机的 DSP 固件。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8adsp`

## 启动条件

- 在 `HKLM\SYSTEM\CurrentControlSet\Services\op8adsp` 下设置 `Start=3` 和 `Mode=3`（DWORD）。通话还需要 `VoiceArm`，见[通话的声音](#通话的声音)。op8slpi 交接完成后，op8qrtr 才加载本驱动。`Mode` 缺失或是其他值时，驱动会加载，但不启动工作线程。
- 固件要预留 ADSP 内存 `[0x91B00000, 0x94000000)` 和 SMEM `[0x80900000, 0x80B00000)`。加载前会检查它们与 Windows 内存没有重叠，并要求 APSS–ADSP 分区还没有用过。卸载时 DSP、供电请求和映射都保留，再次启动前要先重启手机。
- 把本机的 `adsp.mdt`、对应的 `adsp.bNN` 和 `tfa98xx.cnt` 放在 `C:\op8\adsp\`，只允许管理员写入。驱动检查各段的范围，再调用 TrustZone PAS 1 验证固件。功放容器只检查长度、标识、CRC 和描述符范围，不验证签名。对照用的 IN2010 容器为 3861 字节，SHA-256 `567c65a3cbd8fd5c824cbe1490fdb5ba3f31261681d23ff9c7031831470ee4ed`。
- RPMh TCS 2、共享内存、时钟、SE15、功放复位脚和编解码器寄存器要统一安排访问。不要同时运行功放诊断驱动。

## 从启动到出声

1. 工作线程连接共用的 QRTR 目录，请求供电，加载固件，并建立 SMP2P。只有 PAS 验证通过后，Q6 才能解除复位。
2. ACPI 表 `QHE2` 有效并报告 EL2 时，驱动检查固件为流 `0x1800` 建立的 SMMU 路由，启动或加入 APSS 看门狗，再执行 LPASS 的启动步骤。音频 DMA 用的流 `0x1801` 也只检查路由，不写 SMMU 寄存器，见 [Op8Pkg](../../../firmware/Op8Pkg/README.md)。在 EL1 时，Q6 由高通的虚拟机监控器解除复位，音频路由由驱动在共用的 SMMU 事件保护下分配。
3. SMP2P 报告 READY 后，线程轮询 LPASS 的 GLINK FIFO，等待 `apr_audio_svc` 和 `IPCRTR`。APR 就绪后开始处理[播放与录音请求](../../common/audio_shared.h)。READY 之后 APR 建不起来时，线程继续观察 SMP2P 最多一分钟再退出。
4. 第一次播放时，驱动打开 Tertiary MI2S，设置 DMA 路由，准备两颗 TFA9874，打开 ASM 会话 1，先排入六个 240 帧的周期，再打开功放。声音先经过保护处理：200 Hz 高通、功率限制、−3 dBFS 峰值限制和淡入，不额外放大。停止播放后先送三秒静音再断电。功放的设置在这段时间和断电后都保留。
5. 录音时打开 TX 时钟和 SoundWire，设置 WCD938x 的麦克风偏置，把数字麦克风以 +12 dB 接到 decimator 2。ASM 会话 2 提供八个 960 帧的周期。线程把完成的周期按顺序复制到 WaveRT 缓冲区，再重新排入。

功放容器的检查方法与 [NXP 的驱动](https://github.com/LineageOS/android_kernel_oneplus_sm8250/blob/9a15643e7397578ccbc356a20e9cc25c02e114f6/techpack/audio/asoc/codecs/tfa98xx-v6/tfa_container_v6.c#L2444-L2458)相同：偏移 6 处的小端长度是覆盖范围的终点，偏移 10 处的 CRC 覆盖 `[14, size)`。算法为 [IEEE CRC-32](https://codebrowser.dev/linux/linux/include/linux/crc32.h.html#9)，反射多项式 `0xedb88320`，初值和最后的异或值都是 `0xffffffff`。对照容器的 CRC 为 `0x01042048`。不符时停止设置功放，`RingErr=3`。

格式不对的 APR 回复会先被丢弃，不会拿来确认命令或归还周期。录音在排入第一批读取后请求 0.5 ms 的计时器精度，结束时归还，线程退出时也会归还。

保护处理没有温度或振幅反馈。响度校准、同时播放和录音还需要上机验证。

## 通话的声音

[sat.c](src/sat.c) 和 [voice.c](src/voice.c) 通过 `\Callback\Op8Voice` 与 [op8mdm](../../modem/op8mdm/README.md) 配合。通话的语音包由数据机和 DSP 自己交换，走 DSP 专用的 MHI 通道和一块共用的邮箱内存。驱动告诉双方这些东西在哪里，接通播放和麦克风，再按 Android `q6voice.c` 的顺序打开语音会话。DSP 在保护处理之后才混入通话声，所以通话只从听筒播放；免提时两颗扬声器都用听筒设定档的增益。容器里没有这个设定档时，通话没有声音。通话期间，Windows 的录音会停止。

服务值 `VoiceArm`（DWORD）是安全开关，避免这部分出错时每次开机都失败：

| 值 | 含义 |
| --- | --- |
| 没有或 0 | 关闭 |
| 1 | 只在这次启动时打开 |
| 2 或 3 | 打开。启动时加一，正常工作 30 秒后改回 2。日用设为 2 |
| 4 以上 | 连续两次启动都没有走到那一步。重新设置之前保持关闭 |

op8mdm 用 `Sound`（0 未接通，1 接通中，2 已接通，3 失败）和 `Step` 显示状态，说明都在 voice.c 开头。通话时没有向 DSP 发送校准数据。

## 日志和状态

`C:\op8\op8adsp.log` 记录启动阶段和播放、录音的诊断。EL2 路径另写 `C:\op8\op8adsp-el2.log`，看门狗线程写 `C:\op8\op8adsp-wd.log`。OP8H 标记区可用时，偏移 `0xC000` 处保存日志的开头。驱动不从注册表接收命令，只有 WaveRT 回调能控制播放和录音。

| 服务键中的值 | 含义 |
| --- | --- |
| `Stage`、`Err`、`AdspState` | 启动阶段、错误和 SMP2P 状态。18 表示 PAS 验证通过，19 表示 READY |
| `QheCurrentEl`、`El2Path`、`El2Step`、`WdOwner` | 固件的执行级别、走的路径、解除复位的最后一步、看门狗角色（1 启动，2 加入） |
| `AprState`、`AprResponses`、`FwkMajor`、`FwkMinor`、`FwkServices` | 20–27 是 GLINK 与 APR 的阶段。26 表示收到就绪回复，27 表示收到框架版本 |
| `QrtrConnectStatus`、`QrtrDirectoryV1`、`ServeMs` | QRTR 连接状态、二进制快照、工作线程的心跳 |
| `AudioRouteWhy`、`AudioSlot`、`AudioBank` | EL2 路由的检查结果（0 表示存在）、流的槽位和 bank |
| `RingRuns`、`RingPeriods`、`RingStartMs`、`RingErr`、`Underflows` | 成功播放次数、周期数、最近一次成功冷启动用的时间、失败的步骤、欠载次数。功放启动失败时，`RingErr` 和共享的 `Error` 都是 5，DSP 的周期仍继续推进播放位置；这次启动和保持期间的恢复都不计入 `RingRuns` |
| `ActBclk`、`ActWs`、`ActData` | 引脚跳变的取样。只有线程在第一次播放之前就离开音频循环时才会记录 |
| `GuardLeastGain`、`GuardLimited` | 功率限制用过的最小增益（Q16）和被峰值限制的帧数，断电时写入 |
| `MicRuns`、`MicStartMs`、`MicErr`、`MicReads`、`MicErrors` | 录音次数、启动时间、失败的步骤、完成的读取和读取错误。步骤 11 表示第一批读取没能排入 |

## 构建与测试

工具链见[驱动索引](../../README.md#构建)。编译时指定 `OP8_QRTR_EDGE=QrAdsp`，产物没有签名。保护处理有可以在电脑上运行的测试：

```sh
sh tools/test.sh op8adsp
```

来源与许可见 [NOTICE.md](NOTICE.md)。
