# IN2010 Windows audio DSP backend

`op8adsp` boots the OnePlus 8 audio DSP and serves the [op8audio WaveRT endpoints](../op8audio/) through `\Callback\Op8Audio`. It supports one stereo speaker stream and one mono main-microphone stream, both at 48 kHz with 16-bit PCM, and the sound of cellular and Wi-Fi calls. There is no user-mode control interface, file recorder or USB-C audio path.

## Board and service configuration

- Set `Start=3` and `Mode=3` (DWORD) under `HKLM\SYSTEM\CurrentControlSet\Services\op8adsp`. Calls also need `VoiceArm`, see [Call sound](#通话的声音). [op8qrtr](../../platform/op8qrtr/) loads the driver after the op8slpi handoff. Missing or different `Mode` values leave the driver loaded without starting the worker.
- Reserve the ADSP range `[0x91B00000, 0x94000000)` and SMEM range `[0x80900000, 0x80B00000)` in firmware. The loader checks for overlap with Windows RAM and requires a cold APSS–ADSP partition. Unload leaves the DSP, votes and mappings in place. Reboot before starting it again.
- Supply the phone's own `adsp.mdt`, matching `adsp.bNN` files and `tfa98xx.cnt` in `C:\op8\adsp\`. Restrict writes to administrators. The loader checks segment bounds and calls TrustZone PAS 1 for authentication. The amplifier parser checks container size, magic, CRC and descriptor bounds. It does not verify a signature. The reference IN2010 container is 3861 bytes, SHA-256 `567c65a3cbd8fd5c824cbe1490fdb5ba3f31261681d23ff9c7031831470ee4ed`.
- Coordinate access to RPMh TCS 2, shared memory, clocks, SE15, amplifier reset pins and codec registers. Do not run an amplifier probe alongside this driver.

## Boot and streaming

1. The worker connects to the shared QRTR directory, votes for power, loads the firmware and publishes SMP2P. Only after PAS authentication succeeds can the Q6 come out of reset.
2. With a valid QHE2 table reporting EL2, the driver checks the firmware's SMMU route for SID `0x1800`, arms or joins the APSS watchdog and performs the LPASS start sequence. For audio DMA it checks the firmware route for SID `0x1801` without writing SMMU registers. See [Op8Pkg](../../../firmware/Op8Pkg/README.md). At EL1 the Qualcomm hypervisor releases the Q6 and the driver assigns the audio route under the shared SMMU event.
3. After SMP2P READY the worker polls the LPASS GLINK FIFOs for `apr_audio_svc` and `IPCRTR`. APR readiness allows it to serve [playback and capture requests](../../common/audio_shared.h). If APR setup fails after READY, the worker observes SMP2P for up to one minute before exiting.
4. On a cold playback start the driver enables tertiary MI2S, routes DMA, prepares both TFA9874 amplifiers, opens ASM session 1 and queues six 240-frame periods before enabling the amplifiers. The guard applies a 200 Hz high-pass filter, power limits, a −3 dBFS peak limiter and fade-in with no extra input gain. After STOP the worker feeds silence for three seconds before powering down. The amplifier configuration survives this hold and power-down.
5. Capture requests enable TX clocks and SoundWire, configure WCD938x microphone bias and route the digital microphone through decimator 2 at +12 dB. ASM session 2 supplies eight 960-frame periods. The worker copies completed periods to the WaveRT buffer and requeues them in order.

On first load the parser follows [NXP's container check](https://github.com/LineageOS/android_kernel_oneplus_sm8250/blob/9a15643e7397578ccbc356a20e9cc25c02e114f6/techpack/audio/asoc/codecs/tfa98xx-v6/tfa_container_v6.c#L2444-L2458). The little-endian size at offset 6 ends the covered range. The CRC at offset 10 covers bytes `[14, size)` using [IEEE CRC-32](https://codebrowser.dev/linux/linux/include/linux/crc32.h.html#9) with reflected polynomial `0xedb88320`, initial value and final XOR `0xffffffff`. The reference CRC is `0x01042048`. A mismatch stops amplifier setup with `RingErr=3`.

The worker drops malformed APR replies before acknowledging commands or returning periods. Capture requests a 0.5 ms timer resolution after queuing the initial reads and releases it on teardown, including worker exit.

The digital guard has no temperature or excursion feedback. Calibrated loudness and simultaneous playback and recording still need board verification.

<a id="通话的声音"></a>
## Call sound (通话的声音)

[sat.c](src/sat.c) and [voice.c](src/voice.c) work with [op8mdm](../../modem/op8mdm/README.md) through `\Callback\Op8Voice`. The modem and the DSP exchange a call's voice packets by themselves over MHI channels of the DSP's own and a shared mailbox. The driver tells both sides where these are, brings the playback path and the microphone up and opens the voice sessions in the order of Android's `q6voice.c`. The DSP mixes the call in after the guard, so a call is only played on the earpiece, or hands-free on both speakers with the earpiece profile's gain. Without that profile in the container there is no call sound. A recording by Windows stops for the length of a call.

The service value `VoiceArm` (DWORD) is a safety switch, so that a fault in this part cannot stop every boot:

| Value | Meaning |
| --- | --- |
| absent or 0 | Off |
| 1 | On for this start only |
| 2 or 3 | On. Counted up by one at the start, back to 2 after 30 seconds of normal work. Set 2 for daily use |
| 4 or more | Two starts in a row did not get that far. Off until it is set again |

op8mdm shows the state as `Sound` (0 down, 1 coming, 2 up, 3 failed) and `Step`, both explained at the head of voice.c. No calibration data is sent to the DSP for calls.

## Diagnostics

`C:\op8\op8adsp.log` contains the boot stages and stream diagnostics. The EL2 path also writes `C:\op8\op8adsp-el2.log`. The watchdog thread writes `C:\op8\op8adsp-wd.log`. When available, the OP8H marker at offset `0xC000` holds the beginning of the log. The driver does not read registry commands. Only the WaveRT callback controls streaming.

| Service values | Meaning |
| --- | --- |
| `Stage`, `Err`, `AdspState` | Boot progress, error and SMP2P state. Stage 18 marks PAS authentication and 19 marks READY. |
| `QheCurrentEl`, `El2Path`, `El2Step`, `WdOwner` | Firmware level, release path, last release step and watchdog role (1 armed, 2 joined). |
| `AprState`, `AprResponses`, `FwkMajor`, `FwkMinor`, `FwkServices` | Stages 20–27 cover GLINK and APR. Stage 26 marks a ready response and 27 a framework version response. |
| `QrtrConnectStatus`, `QrtrDirectoryV1`, `ServeMs` | QRTR connection status, binary edge snapshot and worker heartbeat. |
| `AudioRouteWhy`, `AudioSlot`, `AudioBank` | EL2 verification result (zero means present), stream slot and bank. |
| `RingRuns`, `RingPeriods`, `RingStartMs`, `RingErr`, `Underflows` | Successful playback runs, periods, last successful cold start time, failure step and underruns. If amplifier start fails, `RingErr` and shared `Error` are 5. DSP periods continue advancing the ring. The failed start and resumes during that hold do not increment `RingRuns`. |
| `ActBclk`, `ActWs`, `ActData` | Pin transitions sampled only if the worker leaves the audio loop before its first playback attempt. |
| `GuardLeastGain`, `GuardLimited` | Minimum gain chosen by the power limiter in Q16 and peak-limited frames, reported on cool-down. |
| `MicRuns`, `MicStartMs`, `MicErr`, `MicReads`, `MicErrors` | Capture runs, start time, failure step, completed reads and read errors. Step 11 means an initial read could not be queued. |

## Build

From the repository root, run the following with the [driver toolchain](../../README.md#构建).

```sh
python3 tools/build.py --wdk "/path/to/Windows Kits/10" --check op8adsp
python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8adsp
```

The build selects `OP8_QRTR_EDGE=QrAdsp`. The second command produces an unsigned driver. See [NOTICE.md](NOTICE.md) for source provenance and licensing.

The daily phone runs the call part from the same code; the file built from this directory, which joins it with the tidied audio part, has not been run on the phone.
