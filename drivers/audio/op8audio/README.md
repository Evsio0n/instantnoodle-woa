# OnePlus 8 Windows speakers and microphone

This PortCls adapter exposes a stereo playback endpoint and a mono main-microphone endpoint through Windows Audio. Both use signed 16-bit PCM at 48 kHz. `Wave` and `Topology` describe playback, `WaveIn` and `TopologyMic` describe recording. The hardware-backed streams use the board's ADSP backend. Windows Audio runs its normal format conversion in shared mode. The engine polls the WaveRT buffer position. The driver supplies no notification events.

## Build

Use Visual Studio 2022 with ARM64 tools, a matching Windows 11 SDK/WDK, and the WDK PortCls import library. Run the build in a Developer Command Prompt.

```cmd
msbuild op8audio.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

The build produces an unsigned ARM64 WDM driver. The board package must supply a signed catalog covering the INF and driver, and provision exactly one root device with hardware ID `ROOT\OP8AUDIO`. This directory contains no installer. For cross-builds with LLVM the list of imported PortCls routines is in [portcls.def](src/portcls.def).

## Backend and lifetime

[op8audio.cpp](src/op8audio.cpp) and [op8adsp](../op8adsp/) share [common/audio_shared.h](../../common/audio_shared.h) and `\Callback\Op8Audio`. The adapter opens the callback during device startup and can retry on RUN. One shared block per direction carries the WaveRT buffer and byte position. The backend handles the DSP, amplifiers and microphone.

RUN publishes a mapped buffer and requests playback or capture. A successful state change only confirms the local transition. The backend sets `Streaming` in the RUN callback to claim the ring before the worker starts. If amplifier start fails, the DSP continues advancing the render position and the backend reports shared `Error=5` and `RingErr=5`.

STOP clears the run request, notifies the backend and then waits up to 100 times for 10 ms while `Streaming` remains set. A state change that times out returns `STATUS_IO_TIMEOUT`. If the buffer is freed or the stream destroyed before acknowledgement, the endpoint retains the mapping, MDL and port reference. A new stream or buffer in that direction returns `STATUS_DEVICE_BUSY` while the backend still owns the ring. After `Streaming` clears, the next stop, allocation or stream open can reclaim the retained buffer. With no further requests, that buffer can remain allocated.

There are no driver-specific settings. The service key records initialization status, requested format, buffer sizes, state changes and `StopStreaming` or `CapStopStreaming` after the wait.

## Checking the endpoints on Windows

Select the onboard speakers as the default output and set a moderate volume. Run `.\play-channels.ps1` in this directory for a left tone, pause and right tone. The script uses the default Windows output. For capture, select the onboard microphone, record a short phrase and play it back.

MIT. [Microsoft WaveRT documentation](https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/introducing-the-wavert-port-driver)
