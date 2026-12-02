# IN2010 speaker amplifier identification

`op8amp.c` is the project's ARM64 control-bus bring-up driver for two TFA9874 amplifiers on SE15. The earpiece is at 0x34 (GPIO91 reset), the bottom speaker at 0x35 (GPIO99 reset). It configures the fixed GENI controller, resets each device, reads revision and status, and reasserts both resets after identification. The driver creates no user device object and exposes no IOCTL. An absent Mode leaves hardware idle. Mode 1 enables the probe. Other modes are rejected.

Build in a VS 2022 Developer Command Prompt with ARM64 build tools and Windows SDK/WDK 10.0.26100.0:

```cmd
msbuild op8amp.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

The publication check compiled and linked an ARM64 native SYS. Runtime acceptance requires each revision's low byte to equal 0x74, Found=2, Stage=5 and Err=0. SE15 and its pins must have a single owner throughout this probe; SE15 is shared on the board. Hardware regression and PnP arbitration remain outstanding for the publication copy.

Playback requires additional work: ADSP boot, APR/ASM/ADM and AFE tertiary MI2S routing (0x1004), clocks, safe amplifier profile and protection, and a Windows render endpoint. A passing ID check does not establish audible Windows playback. The original Android speaker profile, firmware and calibration are external and are not distributed by this component.

Project Windows implementation is MIT. [Reference audio stack](https://github.com/WOA-Project/windows_silicon_qcom_kona/tree/main/Drivers/Audio) · [Linux TFA98xx code](https://github.com/LineageOS/android_kernel_oneplus_sm8250/tree/lineage-24.0/techpack/audio/asoc/codecs/tfa98xx-v6)
