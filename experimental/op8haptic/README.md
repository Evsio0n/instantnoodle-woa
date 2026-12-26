# IN2010 AW8697 bring-up driver

`op8haptic.c` is the native ARM64 board driver used during bring-up, with a bounded publication profile. It owns SE11 in polled GENI I²C mode for one transaction sequence. It handles the AW8697 at 0x5a, GPIO72 reset, controller identification, offset calibration, RAM programming and readback, a single short effect, and transition to standby. This legacy prototype has no user device object or public IOCTL. All hardware addresses are fixed in the build. SE11, its pins and the associated clocks must have a single owner. The program configures them directly; migration to translated PnP/SPB resources is still required for coexistence and suspend.

The daily system has a build of this driver that is loaded by hand only. It carries this phone's factory trim as a constant, so it is not published; the version here reads `TrimLra` from the registry instead.

Build from a VS 2022 Developer Command Prompt with ARM64 build tools and Windows SDK/WDK 10.0.26100.0:

```cmd
msbuild op8haptic.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

A missing `Mode` leaves hardware idle. The service consumes administrator-managed DWORD configuration on load. Mode 1 identifies the device. Mode 2 needs the actual unit's 6-bit `TrimLra` and the owner's matching original `aw8697_haptic_170.bin` in the ACL-protected system drivers directory. The driver validates expected size, header, base address, payload checksum and readback. It selects waveform 1 with no repeats. The firmware and factory calibration data have separate origins and are excluded.

The original project observed ID 0x97, verified 6118 waveform bytes, and observed playing and return to standby. The owner felt vibration with a longer effect in the development build. The publication profile compiled and linked to ARM64 native SYS; its altered file path, calibration handling and exact short effect require a board rerun. Runtime pass criteria include ChipId=0x97, Stage=9, Err=0, RamBytesVerified=6118 and physical feedback followed by standby. Driver load success alone does not qualify the hardware sequence; record Stage and Err.

Project Windows implementation is MIT. Public board/implementation references are external. [OnePlus AW8697](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8250/blob/oneplus/SM8250_Q_10.0/drivers/oneplus/vibrator/aw8697.c)
