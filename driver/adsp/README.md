# IN2010 Windows audio DSP backend

op8adsp implements the board-specific half of the [WaveRT render and capture endpoints](../windows-audio/). It boots the phone's signed ADSP image with Qualcomm PAS ID 1, opens the LPASS GLINK channel apr_audio_svc and exchanges APR messages with the AFE, ADM and ASM services. The Windows development backend drove the TFA9874 pair on tertiary MI2S at 48 kHz and received main-microphone PCM through the SoundWire/DMIC capture path. The Windows port's source and its upstream licenses are documented in [NOTICE.md](NOTICE.md).

## Build

Use Python 3, LLVM Clang with the AArch64 Windows target, lld-link, and ARM64 kernel headers/import libraries from WDK 10.0.26100.0. Keep the sibling windows-audio directory for its shared ABI header. In this directory run:

```sh
python3 build.py --wdk "/path/to/Windows Kits/10" --out build
```

The script accepts explicit --clang and --link paths, compiles and links, then checks the resulting PE machine and native subsystem. The release was cross-built with Clang/LLD and WDK 26100. Package signing and installation are handled by the board integrator.

## Board contract

- This is a legacy, single-owner board backend. UEFI must reserve the current board's ADSP range 0x91B00000–0x94000000 (exclusive end) and the matching SMEM area. Its owner must arbitrate RPMh slots, clocks, shared memories, SE15 and codec registers with other drivers. The code checks the board firmware tag and rejects overlapping Windows RAM before starting the DSP. Keep the separate amplifier ID probe out of a playback session.
- Provide the matching original adsp.mdt and its split adsp.bNN segments plus tfa98xx.cnt privately in the system-administrator-controlled directory `%SystemRoot%\System32\drivers\op8adsp\`. The loader bounds ELF32 segments to the reserved region and uses PAS authentication. The paired speaker profile observed on IN2010 is 3861 bytes, SHA-256 `567c65a3cbd8fd5c824cbe1490fdb5ba3f31261681d23ff9c7031831470ee4ed`. Compare that digest when staging. The driver checks size, magic and CRC before the board-specific parser consumes it.
- The [audio DMA owner](../audio-dma/) supplies the companion PnP interface.
- The service reads Mode as a DWORD at load. Missing or zero is idle, 1 requests ADSP boot/READY, 2 also checks APR service reachability, and 3 starts the WaveRT backend. Mode 3 opens the dedicated audio DMA owner before touching the hardware and reports DmaStatus on failure.
- The board must provide a real PnP requester for stream 0x1801, with its translated DMA domain established through the platform's IORT and SMMU, and publish the audio owner interface described in audio_dma.h. Its open file must hold runtime power and protect resources until the backend releases it. Enabling its ACPI node and proving those routes on this firmware are outstanding integration steps. An ACPI identity alone cannot validate isolation.
- audio_dma.h gets the PDO's Windows DMA adapter, allocates one page-aligned 32 KiB common buffer per active direction and uses the returned logical addresses in APR. The DSP protocol encodes the board stream tag separately. Only confirmed DSP shutdown permits release of live DMA resources. On failed shutdown the backend retains the owner, adapter and buffers until board reset. During the whole active session, forced sleep, provider removal or surprise removal require platform-led DSP quiescence before the DMA domain or memory can disappear.
- WaveRT calls use the v2 fixed-size shared block at PASSIVE_LEVEL, at most one stream per direction. STOP serializes with the DSP worker and removes its ring reference before returning. The kernel backend exposes no device-control interface to user space; microphone samples are consumed through the OS capture endpoint. The digital guard handles transient peaks and signal power. Full vendor DSP excursion/thermal protection and a calibrated production loudness limit still need integration.

## Verification

The legacy development pair completed two Windows speaker endpoint runs with both amplifiers active, 1174 and 1164 write completions, zero write errors and zero reported underflows. A six-second Windows microphone test produced 576000 PCM bytes at 48 kHz, mono S16, with peak 501, RMS 118 and 317 DSP reads with zero read errors. These records establish the original board hardware paths. This publication replaces the DMA and ring-lifetime implementations and has not had the same on-device regression.

For a release regression, capture the firmware build, endpoint and backend versions, validate the actual audio-requester translation/ownership, then exercise channel-specific render, microphone capture, mute, STOP/RUN cycling and a controlled shutdown. Check audible channel assignment, nonconstant capture samples, monotonically advancing ring positions, start/stop counters and clean release of DMA ownership. Sustained duplex operation and suspend/resume need their own checks.
