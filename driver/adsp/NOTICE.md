# Source and licensing

This directory contains the project's Windows adaptation of the OnePlus 8 audio implementation. The upstream repository identifies APSL 2.0 as its license in its README. The full license accompanies the adapted sources. The upstream snapshot used for the provenance audit is [Evsio0n/instantnoodle-xnu at 7ae24f50](https://github.com/Evsio0n/instantnoodle-xnu/tree/7ae24f503c7ae87a873f5dcb62c4a44269bb5ef7). Its README credits HackiOS and the OnePlus 8 work in iphont-xnu-kernel. The Windows port was made between 2026-12-02 and 2026-12-11.

| Windows files | Implementation lineage and public changes |
|---|---|
| op8adsp.c, adsp.inc | hk_adsp.c and the project's Windows SLPI bring-up. Fixed ADSP carveout, Windows PAS/SMEM integration, the start steps after authentication at EL2. |
| aprlink.inc | hk_adsp.c GLINK/APR and hk_sound.c AFE transport, ported to Windows. Removed the debug command dispatcher. |
| stream.inc | hk_sound.c ASM/ADM render path. At EL1 it routes the audio stream through a bypass context bank, at EL2 it checks the firmware's route. |
| amp.inc | instantnoodle_speaker.c and instantnoodle_i2c.c. Windows polled control path for the TFA9874 pair; requires the original speaker container. |
| mic.inc | hk_mic.c. Windows SoundWire/TX/DMIC initialization, capture and teardown. Publishes samples only to the active WaveRT stream. |
| ring.inc | Windows endpoint glue with hk_sound.c period-buffer handling, warm hold and hardware start/stop. Uses the WaveRT callback contract of ../windows-audio. |
| guard.inc | hk_guard.c. Fixed-point high-pass filter, power envelopes, peak limiter and fade adapted to the Windows PCM stream. |
| qrtr/channel.h, qrtr/windows.inc | The IPCRTR channel on the same GLINK reader, for the shared QRTR directory (../qrtr). |

The above adapted files are distributed under the [Apple Public Source License 2.0](LICENSE-APSL-2.0.txt). The endpoint shared header has its own notice in the windows-audio directory. The WDK, OEM signed DSP image, speaker container and device calibration remain separately supplied. No Android firmware, factory calibration dump, signing material, recorded speech or WDK header is included here.
