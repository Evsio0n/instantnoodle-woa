# IN2010 Windows audio DSP backend

op8adsp implements the board-specific half of the [WaveRT render and capture endpoints](../windows-audio/). It boots the phone's signed ADSP image with Qualcomm PAS ID 1, opens the LPASS GLINK channel apr_audio_svc and exchanges APR messages with the AFE, ADM and ASM services. The Windows development backend drove the TFA9874 pair on tertiary MI2S at 48 kHz and received main-microphone PCM through the SoundWire/DMIC capture path. The Windows port's source and its upstream licenses are documented in [NOTICE.md](NOTICE.md).

This is the version the development phone runs every day (since 2026-12-11 with the firmware at EL2).

## Build

```sh
python3 ../build.py --wdk "/path/to/Windows Kits/10" op8adsp
```

See [../README.md](../README.md#构建) for the toolchain. Signing and installation are up to the integrator.

## Board contract

- This is a legacy, single-owner board driver. UEFI must reserve the ADSP range 0x91B00000–0x94000000 (exclusive end) and the matching SMEM area. RPMh slots, clocks, shared memory, SE15 and the codec registers must not be used by another driver at the same time. The code checks the board firmware tag and refuses to start the DSP when its range overlaps Windows RAM. Do not run the separate amplifier probe during playback.
- Put your own phone's `adsp.mdt`, the `adsp.bNN` segments and `tfa98xx.cnt` in `C:\op8\adsp\`. The directory must be writable by administrators only. The loader bounds the ELF32 segments to the reserved region, and TrustZone authenticates the image (PAS 1). The speaker container seen on IN2010 is 3861 bytes, SHA-256 `567c65a3cbd8fd5c824cbe1490fdb5ba3f31261681d23ff9c7031831470ee4ed`; size, magic and CRC are checked before it is parsed.
- `Mode` (DWORD in the service key): 0 or missing does nothing, 1 starts the ADSP, 2 also opens APR, 3 also serves the WaveRT endpoints. The daily system uses 3, and [op8qrtr](../qrtr/) loads the driver.
- With the firmware at EL2 nobody else releases the ADSP from reset after TrustZone's authentication, so the driver does it (`adsp.inc` El2Start) with the APSS watchdog armed, and only after authentication succeeded. The SMMU route of the audio stream 0x1801 comes from the firmware ([Op8Pkg](../../edk2/Op8Pkg/README.md), `QHEE_EL2_DSP_STREAMS`); the driver checks it and writes no SMMU register. At EL1 the driver sets up that route itself.
- The WaveRT side uses one shared block per direction ([op8audio_shared.h](../windows-audio/op8audio_shared.h)), at most one stream per direction. There is no device-control interface for user space.
- The digital guard limits transient peaks and signal power. The vendor's excursion and thermal protection and a calibrated loudness limit are not integrated.

Up to commit `16380a1` this directory held a variant that took a Windows DMA adapter from the [audio DMA owner](../audio-dma/). It never ran on the phone; its client code is now in that directory.

## Verification

Two Windows speaker runs with both amplifiers active completed 1174 and 1164 writes with zero write errors and zero underflows. A six-second Windows microphone recording gave 576000 PCM bytes at 48 kHz, mono S16, peak 501, RMS 118, 317 DSP reads and no read error. At EL2 the DSP is ready about 19 ms after its start, and playback is free of errors (2026-12-11).

Recording while playing, level calibration and USB-C audio still need their own checks.
