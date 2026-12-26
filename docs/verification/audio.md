# IN2010 Windows 双扬声器与主麦克风

本次真机验证在运行 Windows 11 ARM64 的 OnePlus 8 IN2010 上完成。播放和采集都通过 Windows 声音端点，开发机使用自研 op8audio（PortCls/WaveRT）和 op8adsp（音频 DSP 后端）。独立的 op8amp 用于检查功放控制接口；运行播放后端时应由它独占 SE15 与功放复位资源。

| 通路 | 接口与硬件 | 真机结果 |
| --- | --- | --- |
| 播放 | Windows WaveRT 48 kHz、16 位、双声道 → ASM / ADM → AFE 0x1004 → tertiary MI2S → 两颗 TFA9874 | 机主听到耳端及底部的测试音。一次完整记录送出 320 个周期，0 写错、0 欠载；两颗功放进入 operating（state 9），停止后进入掉电。 |
| 录音 | DMIC2 → TX macro / AFE 0xB037 → ADM / ASM → Windows WaveRT 48 kHz、16 位、单声道 | Windows 标记播放与录音端点均为 OK。通过 Windows 默认录音设备采集 6 秒，得到 288,000 帧、576,000 字节 PCM。后端 317 次读、0 错误，起流约 94 ms。 |

## 对应的开发版本

- 实测的 op8audio 包版本为 **1.0.0.2**，INF 硬件 ID 为 `ROOT\OP8AUDIO`。设备管理器实例可能采用 `ROOT\MEDIA\…`；当轮系统显示的播放和采集友好名分别为 `Speakers (OnePlus 8 Speakers)` 和 `Microphone (OnePlus 8 Speakers)`。
- 低延迟轮的渲染队列为 6 × 5 ms。两次从掉电状态启用功放，后端分别记录 136 ms 和 39 ms，均无欠载。这两个值是路径启动时间，30 ms 是队列长度，均不能直接代表声音到达人耳的总延迟。
- 较早的独立 DSP 采集由机主回听确认有语音。上述 **Windows 端点**录音另经离线统计核实：Peak 501，RMS 118.2（−48.9 dBFS）。文件、原始音频和设备日志均留在测试机环境中。
- 原机功放配置、音频 DSP 固件和相应供电/DMA 所有权属于硬件集成依赖。开发版实测记录和本次可公开源码的构建检查分别记录。蓝牙通话、USB-C 音频、满功率保护、睡眠恢复和同时录放需要各自验证。

用于识别这组开发制品的本地归档 SHA-256 为 `de117d0d49221c0cce390e960c3227808bb532d54c3829797da31da015a6f600`（op8audio.sys）和 `e83ec7afb9c5f3d9d9ccf37acbd35f86c4d6f498267f7f41f6eec516126ac9ea`（op8adsp.sys）。这两个值标识留存文件，并与随后经 SSH 读回的手机服务映像一致。[归档构建与固件清单](audio-baseline/README.md)。公开源码配对使用 v2 缓冲协议、同步 STOP 与系统 DMA 适配器；新的构建输出需单独回归。

**复建条件。** 公开前端包版本为 1.0.1.0。前后端应一起构建、配套部署，STOP 返回时后端应已停止访问 WaveRT 缓冲。音频模式还要求平台提供能代表实际 SID 0x1801 的 DMA 请求者，并以其设备路径绑定有效的 IORT/DMA 映射。[DMA 接口及 ACPI 示例](../../experimental/op8audiodma/)用于集成这一契约；原开发机实测使用了不同的 DMA 配置。本机的原厂固件、功放 container 和 Windows 签名材料均由构建者准备。

## 回归步骤

1. 确认系统选中板载扬声器，先以低音量分声道播放；记录两颗功放的状态、写入完成数以及 underrun。检查停止后不再消费已释放的播放缓冲。
2. 选择板载麦克风。先确认应用获得系统麦克风权限，再以单声道 PCM16 48 kHz 录取一段经同意的测试声音。记下实际输入端点、起停状态和读错误计数。
3. 在本地检查 WAVE，诊断只需分享聚合值。可选的 `--expected-frames` 指定预期长度；这里用的是 6 秒录音。采集和播放测试均应进行一次停止后重新开始的回归。

```sh
python3 drivers/audio/op8audio/tests/check_capture.py sample.wav --expected-frames 288000
```

开发者也可在宿主机上独立核对与后端相同的数字限幅代码。测试只在内存中生成信号并核对输出峰值与声道隔离：

```sh
cd drivers/audio/op8adsp
cc -std=c11 -Itests/host -Isrc tests/test_guard.c src/guard.c -o /tmp/op8-check-guard
/tmp/op8-check-guard
```

[WaveRT 前端](../../drivers/audio/op8audio/) · [ADSP 后端](../../drivers/audio/op8adsp/) · [SE15 功放诊断](../../experimental/op8amp/) · [硬件支持表](../hardware.md)
