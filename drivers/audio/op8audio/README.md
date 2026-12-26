# op8audio：扬声器与麦克风端点

op8audio 是一支 PortCls 驱动，在 Windows 里提供立体声扬声器和单声道主麦克风两个端点，都是 48 kHz、16 位 PCM。`Wave` 和 `Topology` 负责播放，`WaveIn` 和 `TopologyMic` 负责录音。真正的声音由 [op8adsp](../op8adsp/) 处理。共享模式下，格式转换由 Windows 完成。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：[op8audio.inf](op8audio.inf)，根设备 `ROOT\OP8AUDIO`，只能建立一个。本目录没有安装程序，签名的目录文件（.cat）要自行准备。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8audio`

## 与 op8adsp 的配合

[op8audio.cpp](src/op8audio.cpp) 与 op8adsp 共用 [common/audio_shared.h](../../common/audio_shared.h) 和 `\Callback\Op8Audio`。设备启动时打开回调，RUN 时可以再试一次。播放和录音各有一块共享结构，里面是 WaveRT 缓冲区和字节位置。音频引擎轮询这个位置，驱动不提供通知事件。

RUN 交出已映射的缓冲区，请求开始播放或录音。状态切换成功只表示本机这一侧完成。op8adsp 在回调里设置 `Streaming`，先占住缓冲区，再启动工作线程。功放启动失败时，DSP 仍会推进播放位置，并报告共享的 `Error=5` 和 `RingErr=5`。

STOP 先清除运行请求并通知 op8adsp，`Streaming` 还没有清除时，每次等 10 ms，最多等 100 次。超时返回 `STATUS_IO_TIMEOUT`。如果对方还没放手，缓冲区就被释放或流被关闭，端点会保留映射、MDL 和端口引用。这段时间里，同方向的新流或新缓冲区得到 `STATUS_DEVICE_BUSY`。`Streaming` 清除后，下一次停止、分配或打开会收回这块缓冲区。如果之后没有任何请求，它会一直留着。

没有需要设置的值。服务键记录初始化状态、请求的格式、缓冲区大小、状态切换，以及等待之后的 `StopStreaming` 或 `CapStopStreaming`。

## 在 Windows 上检查

把板载扬声器设为默认输出，音量调到中等，运行本目录的 `.\play-channels.ps1`，会依次听到左声道、停顿、右声道。检查录音时，选择板载麦克风，录一句话再播放。

## 用 Visual Studio 编译

需要 Visual Studio 2022 的 ARM64 工具、Windows 11 SDK/WDK 和 PortCls 导入库，在 Developer Command Prompt 里运行：

```cmd
msbuild op8audio.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

用 LLVM 编译时，要导入的 PortCls 函数列在 [portcls.def](src/portcls.def)。

MIT。参考：[Microsoft WaveRT](https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/introducing-the-wavert-port-driver)
