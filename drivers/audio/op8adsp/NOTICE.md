# Source and licensing

The Windows IN2010 port derives from [Evsio0n/instantnoodle-xnu at 7ae24f50](https://github.com/Evsio0n/instantnoodle-xnu/tree/7ae24f503c7ae87a873f5dcb62c4a44269bb5ef7). The upstream README identifies APSL 2.0 as its license and credits HackiOS and the OnePlus 8 work in iphont-xnu-kernel. Modified 2026-12-02 to 2026-12-18 for Windows ARM64, including the module split and removal of bring-up controls.

The following modules and their matching headers are distributed under the [Apple Public Source License 2.0](../../../LICENSES/APSL-2.0.txt).

| Windows sources | Implementation lineage and adaptations |
| --- | --- |
| op8adsp.c, adsp.c, smem.c | hk_adsp.c and the project's Windows SLPI driver. Service lifetime, logging, fixed ADSP carveout, PAS, SMEM, SMP2P and post-authentication start at EL2. |
| aprlink.c, afe.c | hk_adsp.c GLINK/APR and hk_sound.c AFE transport. A single Windows worker serves the endpoints. |
| src/core/qrtr_channel.c, src/qrtr.c | IPCRTR on the hk_adsp.c GLINK reader, with service discovery and snapshots through the shared Windows QRTR provider. |
| stream.c | hk_sound.c ASM/ADM render path and audio DMA route assignment at EL1 or verification at EL2. |
| amp.c | instantnoodle_speaker.c and instantnoodle_i2c.c. Windows polled control of the TFA9874 pair using the original speaker container. |
| mic.c | hk_mic.c. Windows SoundWire, TX and DMIC setup, WaveRT capture and teardown. |
| ring.c | Windows callback and endpoint glue with hk_sound.c period-buffer handling, warm hold and hardware start and stop. |
| sat.c, voice.c | instantnoodle_cell.c and hk_mic.c. The DSP's own MHI channels to the modem and the voice sessions of a call. |
| guard.c | hk_guard.c. Fixed-point high-pass filter, power envelopes, peak limiter and fade for the Windows PCM stream. |

The [endpoint shared header](../../common/audio_shared.h), [shared QRTR code](../../common/NOTICE.md) and [board helpers](../../common/) carry their own notices. The WDK, OEM signed DSP image, speaker container and device calibration are supplied separately. No Android firmware, factory calibration dump, signing material, recorded speech or WDK header is included here.
