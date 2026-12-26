# op8amp：功放诊断

op8amp 用来单独检查扬声器的两颗 TFA9874 功放：识别芯片，或在不出声的情况下看它们有没有收到 MI2S 时钟。两颗功放都接在 SE15：听筒在 0x34（GPIO91 复位），底部扬声器在 0x35（GPIO99 复位）。它没有用户设备，也没有 IOCTL，结果写在服务键下的 DWORD。

- **状态**：不在日用路径上，留作诊断工具。
- **安装**：传统服务，手动启动。没有设置 `Mode` 时不碰硬件。**不要与 [op8adsp](../../drivers/audio/op8adsp/) 同时运行。**
- **构建**：用 Visual Studio 编译，见下文。

## 谁控制扬声器

| 部分 | 负责什么 |
| --- | --- |
| op8amp（本目录） | 单独识别芯片或测量时钟。它会复位两颗功放，运行时必须独占 SE15 |
| [op8adsp](../../drivers/audio/op8adsp/) | 真正的播放，走 APR/ASM/ADM 和 AFE Tertiary MI2S 端口 0x1004。播放期间由它控制 SE15、选择每颗功放的设定档，并配合声音保护处理启动和停止 |
| [op8audio](../../drivers/audio/op8audio/) | Windows 的播放和录音端点，与 op8adsp 交换 PCM |

op8adsp 或系统的 SPB 驱动正在使用 SE15 时，不要启动 op8amp。要测量时钟，应由 AFE 送出静音，并且**只让 op8amp** 控制功放。SE15 上还有其他设备。这支驱动的硬件资源是写死的，资源分配和睡眠都没有处理。

## 设置与结果

| `Mode`（DWORD） | 作用 |
| --- | --- |
| 没有或 0 | 不碰硬件 |
| 1 | 复位两颗芯片，读取版本和状态。应看到 `Found=2`、`Stage=5`、`Err=0`，`Rev34`、`Rev35` 的低字节为 0x74 |
| 2 | 识别之后，每颗最多等 50 ms 看有没有时钟。`Clks34`、`Clks35` 表示看到时钟，`ClksMs34`、`ClksMs35` 是经过的毫秒数，`State34`、`State35` 的位 0–3 是状态、位 8 是功放开启位。先看 `Err`、`Err34` 和 `Err35` 再用这些读数。AFE 没有运行时，看不到时钟是正常的。结束后两颗芯片都回到复位 |

模式 2 在取样前确认功放没有开启，结束前再确认一次，并核对已经断电。开发时的一次测量里出现过 `State35=0x107`；现在的读回检查是之后加上的，还要上机验证。要出声，必须由 op8adsp 处理设定档和保护。功放的容器和校准文件要自行从合法来源取得。

## 实测

开发时两颗芯片的版本都是 0x0C74。ADSP 送出 3.072 MHz 位时钟时，两颗都在 2 ms 后报告有时钟；端口停止时，50 ms 后仍没有。另一次播放中，op8adsp 载入设定档，两颗功放进入工作状态 9，400 个周期全部完成，没有写入错误或欠载，之后断电并回到复位。这些结果来自完整的开发环境；公开的这支驱动只验证过编译和链接。

功放没有独立的 Windows 音量控制。完整的 Android 扬声器保护和每台手机的阻抗校准还没有做。

## 用 Visual Studio 编译

需要 ARM64 C 工具和 Windows SDK/WDK 10.0.26100.0：

```cmd
msbuild op8amp.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

参考：[Kona 音频](https://github.com/WOA-Project/windows_silicon_qcom_kona/tree/main/Drivers/Audio)、[Linux 的 TFA98xx 驱动](https://github.com/LineageOS/android_kernel_oneplus_sm8250/tree/lineage-24.0/techpack/audio/asoc/codecs/tfa98xx-v6)
