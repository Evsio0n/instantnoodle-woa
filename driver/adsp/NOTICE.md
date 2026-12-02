# Source and licensing

This directory contains the project's Windows adaptation of the OnePlus 8 audio implementation. The upstream repository identifies APSL 2.0 as its license in its README. The full license accompanies the adapted sources. The upstream snapshot used for the provenance audit is [Evsio0n/instantnoodle-xnu at 7ae24f50](https://github.com/Evsio0n/instantnoodle-xnu/tree/7ae24f503c7ae87a873f5dcb62c4a44269bb5ef7). Its README credits HackiOS and the OnePlus 8 work in iphont-xnu-kernel. This public Windows version was adapted on 2026-12-02.

| Windows files | Implementation lineage and public changes |
|---|---|
| op8adsp.c, adsp.inc | hk_adsp.c and the project's Windows SLPI bring-up. Fixed ADSP carveout, Windows PAS/SMEM integration, typed settings, bounded OEM inputs, cleanup. |
| aprlink.inc | hk_adsp.c GLINK/APR and hk_sound.c AFE transport, ported to Windows. Removed the debug command dispatcher. |
| stream.inc | hk_sound.c ASM/ADM render path. Uses OS logical DMA addresses returned for the audio requester. |
| amp.inc | instantnoodle_speaker.c and instantnoodle_i2c.c. Windows polled control path for the TFA9874 pair; requires the original speaker container. |
| mic.inc | hk_mic.c. Windows SoundWire/TX/DMIC initialization, capture and teardown. Publishes samples only to the active WaveRT stream. |
| ring.inc | Windows endpoint glue with hk_sound.c period-buffer handling, warm hold and hardware start/stop. Uses the common version-2 WaveRT callback contract. |
| guard.inc | hk_guard.c. Fixed-point high-pass filter, power envelopes, peak limiter and fade adapted to the Windows PCM stream. |

The above adapted files are distributed under the [Apple Public Source License 2.0](LICENSE-APSL-2.0.txt). The newly written audio_dma.h and build.py are covered by the repository's MIT license. The endpoint shared header has its own notice in the windows-audio directory. The WDK, OEM signed DSP image, speaker container and device calibration remain separately supplied. No Android firmware, factory calibration dump, signing material, recorded speech or WDK header is included here.
