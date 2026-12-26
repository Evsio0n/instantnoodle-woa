# IN2010 TFA9874 speaker amplifier control

The OnePlus 8 uses two TFA9874 amplifiers on SE15. The earpiece is at 0x34 (GPIO91 reset) and the bottom speaker at 0x35 (GPIO99 reset). This ARM64 bring-up driver configures the fixed GENI I²C controller, identifies the devices and can sample their MI2S bit-clock status. Results are DWORDs under its service key. It creates no user device or IOCTL.

The daily system does not run this driver. It is kept as a diagnostic tool.

## Which component owns the speakers?

| Component | Responsibility |
| --- | --- |
| This directory (op8amp) | Standalone identification or silent clock measurement. It pulses both resets and requires exclusive SE15 access. |
| [ADSP backend](../../drivers/audio/op8adsp/) | The physical playback path uses APR/ASM/ADM and AFE tertiary MI2S port 0x1004. Its amplifier helper owns SE15 throughout playback, selects each amplifier's profile and coordinates start/stop with the PCM guard. |
| [Windows audio endpoint](../../drivers/audio/op8audio/) | The WaveRT adapter provides the Windows render and capture interfaces and exchanges PCM with the backend. |

Do not start op8amp while the backend's amplifier helper or an OS SPB driver owns SE15. To measure the live bit clock, use a board integration where the AFE supplies silence and **only op8amp** controls the amplifiers. SE15 is shared with other board devices. This prototype uses fixed resources; production PnP arbitration and suspend/resume remain integration work.

## Build and modes

Build in a Visual Studio 2022 Developer Command Prompt with ARM64 C tools and Windows SDK/WDK 10.0.26100.0:

```cmd
msbuild op8amp.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

| Mode (REG_DWORD) | Operation and results |
| --- | --- |
| 0 or absent | Leave hardware idle. |
| 1 | Release/reset each device and read its revision/status. Check Found=2, Stage=5, Err=0, and the low byte of Rev34/Rev35 equal to 0x74. |
| 2 | Identify both chips, then test for clocks for up to 50 ms each. Clks34/35 indicates clock seen and ClksMs34/35 records elapsed milliseconds. State34/35 reports state in bits 0–3 and the observed amplifier-enable bit in bit 8. Check Err and both Err34/35 before using readings. A zero clock result is expected when the AFE is off. Both devices return to hardware reset. |

Mode 2 in this source verifies the amplifier-enable bit is clear before sampling clocks, checks it again before shutdown, and verifies powerdown. The original board run recorded State35=0x107 once during the clock check; the readback check is a release change that still needs a hardware regression. Audio output requires the backend's profile handling and protection. The original speaker container and calibration files must be provided separately from an authorized source.

## Physical evidence

In the development build both chips reported revision 0x0C74. With the ADSP generating a 3.072 MHz bit clock, both chips reported CLKS after 2 ms. With the port stopped both reported no clock after 50 ms. In a separate playback run the backend loaded the board profiles, both amplifiers entered operating state 9, 400 of 400 periods completed with zero write errors or underflows, then both powered down and returned to reset. These are observations from the complete development setup; the offline release build verifies compilation and linking of the standalone control driver. No captured audio or recordings are distributed here.

The amplifier gain path has no independent Windows volume control. The streaming backend guards the 48 kHz stereo samples and controls the amplifiers around silent periods. Validating the full Android speaker protection and per-unit impedance calibration requires separate work. [Kona audio stack](https://github.com/WOA-Project/windows_silicon_qcom_kona/tree/main/Drivers/Audio) · [Linux TFA98xx implementation](https://github.com/LineageOS/android_kernel_oneplus_sm8250/tree/lineage-24.0/techpack/audio/asoc/codecs/tfa98xx-v6)
