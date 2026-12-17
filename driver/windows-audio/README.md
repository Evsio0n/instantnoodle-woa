# OnePlus 8 Windows speakers and microphone

This PortCls adapter exposes a stereo playback endpoint and a mono main-microphone endpoint through Windows Audio. Both use signed 16-bit PCM at 48 kHz. `Wave` and `Topology` describe playback, `WaveIn` and `TopologyMic` describe recording. The hardware-backed streams use the board's ADSP backend. Windows Audio runs its normal format conversion in shared mode. The engine polls the WaveRT buffer position; this implementation does not supply notification events.

## Build

Use Visual Studio 2022 with ARM64 tools, a matching Windows 11 SDK/WDK, and the WDK PortCls import library. From a Developer Command Prompt:

```cmd
msbuild op8audio.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

The build produces an unsigned ARM64 WDM driver. The board package must supply a signed catalog covering the INF and driver, and provision exactly one root device with hardware ID `ROOT\OP8AUDIO`. This directory contains no installer. For cross-builds with LLVM the list of imported PortCls routines is in [portcls.def](portcls.def).

## Backend and lifetime

Both drivers must build against [op8audio_shared.h](op8audio_shared.h). The frontend owns one stream per direction. Creating a stream acquires a reference to the named callback object. Entering RUN passes the checked kernel mapping of that stream's PortCls-owned MDL to the compatible backend. The magic number and the size of the block identify a compatible backend. The backend renders on TERT_MI2S and captures from the onboard DMIC path. Hardware protection, amp configuration and microphone bias belong to the backend.

STOP runs at PASSIVE_LEVEL. It tells the backend to stop and waits until the backend no longer reads the ring, for at most one second. After that the frontend unmaps and releases the buffer. A backend that hangs for longer than that could still touch the old buffer; this has not been seen on the phone.

This is the daily version, 1.0.0.2, paired with the daily [op8adsp](../adsp/). Commit `16380a1` has an untested variant (1.0.1.0) with an explicit acceptance flag and a strict release contract. The two use different magic numbers and cannot be mixed.

## Device results and reproduction

On the development phone the earlier endpoint package rendered a left-channel, pause, right-channel sequence through Windows. The owner identified sound at both the earpiece and bottom speaker. A subsequent two-run capture of backend counters reported zero playback underruns. The main-microphone WaveRT endpoint appeared under Windows Sound. The WinMM capture of the default endpoint yielded 576,000 bytes of PCM in six seconds. The backend logged a 94 ms microphone start, 317 reads and zero errors. The separate DSP-path recording was audibly confirmed by the owner. The recorded voice and machine logs are private.

1. With the matching backend active, select the onboard speaker as the Windows default output and set a moderate system volume. Execute `./play-channels.ps1` in PowerShell. Listen for the left, pause and right sequence; confirm each physical transducer separately.
2. Select the onboard microphone as the default recording device. Use Windows Sound Recorder or another app to record six seconds of a known sound. Check the selected endpoint, captured duration, content on playback and the change from quiet to sound. A nonempty byte count establishes only delivery of samples. For direct comparison with the laboratory result, request 48 kHz, mono, 16-bit PCM; a WAV header is additional to the 576,000 PCM bytes.
3. Exercise closing a stream during playback/capture, reopening it, simultaneous input/output and orderly backend unload. The driver built from this directory with [build.py](../build.py) is identical to the one on the phone.

The frontend, INF and test-tone code are original board code under the repository MIT license. [Microsoft WaveRT documentation](https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/introducing-the-wavert-port-driver)
