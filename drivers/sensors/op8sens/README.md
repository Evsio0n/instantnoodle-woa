# IN2010 sensor reports for Windows

[op8sens.c](src/op8sens.c) consumes `OP8_SAMPLE` from [op8slpi](../op8slpi/) through `\Callback\Op8Sensors` at PASSIVE_LEVEL. The producer owns the sample until the synchronous callback returns. Both drivers use [common/sensor_sample.h](../../common/sensor_sample.h). There is no direct sensor access, user-mode injection interface or registry configuration.

The 1309-byte [VHF descriptor](src/descriptor.c) uses HID sensor page `0x20`. Report IDs and sample kinds have separate numbering.

| Report ID | Input |
| --- | --- |
| 1 | Acceleration in hundredths of g with axes negated |
| 2 | Illuminance in tenths of lux, with AutoBrightnessPreferred (`0x04E2`) set in the feature report |
| 3 | Angular velocity in hundredths of a degree per second |
| 4 | Near or far: Human Presence (`0x04B1`), from which Windows takes "detected", and nominal distances of 10 or 100 mm |

Magnetometer samples have no HID report. A 20 ms timer checks for pending samples. Reporting defaults to 100 ms per sensor. Proximity samples reset the last-send timestamp. `GET_INPUT_REPORT` returns a copy of the latest stored report with its event byte set to `SEL_EVENT_POLL_RESPONSE`. `SET_FEATURE` updates local reporting, power, interval and sensitivity fields. Only reporting and interval affect submission. No feature changes are sent to the producer.

Reporting and power each use one-based selector positions 1–6. If either is outside this range, `SET_FEATURE` returns `STATUS_INVALID_PARAMETER` and leaves all settings unchanged.

The service key records setup status, `DescBytes`, `Notified`, `LastSubmit` and per-report counts and settings (`S1`–`S4`, `T1`–`T4`, `R1`–`R4`). Check `Callback` if the device enumerates without samples.

## Build

Use a VS 2022 Developer Command Prompt with ARM64 build tools and the Windows 11 SDK/WDK 10.0.26100.0.

```cmd
msbuild op8sens.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

`op8sens.inf` binds a provisioned `ROOT\OP8SENS` instance and requests the inbox VHF lower filter. Catalog and signing are separate packaging steps.

Project source is MIT. Use the WDK and Windows VHF under their respective Microsoft terms. [VHF interface](https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/virtual-hid-framework--vhf-) · [HID Usage Tables](https://usb.org/hid)
