# IN2010 sensor reports for Windows

`op8sens.c` is the project's ARM64 KMDF/VHF consumer. It receives a fixed-size `OP8_SAMPLE` from a trusted kernel producer via `\Callback\Op8Sensors`, validates the sensor kind, converts fixed-point units and submits HID input reports for accelerometer, light, angular velocity and proximity. The magnetometer kind is reserved in the shared ABI. Proximity expresses near/far using nominal distances. The ALS payload supplies illuminance only, so the light sensor declares no colour fields, and it marks itself as the auto-brightness sensor (usage 0x4E2 in its feature report). The producer and the Android sensor registry are separate dependencies.

The public descriptor in `descriptor.h` describes this project's packet structures using USB HID Usage Tables page 0x20. The white-paper sample text, extracted header and descriptor used by the development build are excluded. The producer owns the payload until its synchronous callback returns at PASSIVE_LEVEL. There is no user-facing sample-injection IOCTL. The HID feature path checks the report ID, length, reporting selector and power selector; the periodic submission path requires a real sample.

Build in a VS 2022 Developer Command Prompt with ARM64 build tools and the Windows 11 SDK/WDK 10.0.26100.0:

```cmd
msbuild op8sens.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

`op8sens.inf` binds a provisioned ROOT\OP8SENS instance and requests the inbox VHF lower filter. Signing/catalog generation for distribution is a separate packaging step. The publication check compiled and linked the ARM64 native SYS against WDK 26100 and verified packed input sizes 10/11/9/6 and feature sizes 15/15/15/15 including report IDs; since the 2026-12-11 light-sensor change they are 10/5/9/6 and 15/16/15/15. On the development phone (2026-12-11) the same two light-sensor changes in the development build made Windows report the sensor as auto-brightness preferred and not colour-capable, and display auto-brightness then followed a covered sensor and a flashlight. The new descriptor and INF still require hardware regression. Verify a live producer, HID enumeration, Windows sensor API reports changing with motion/light/proximity, and suspend/restart.

Project source is MIT. Use the WDK and Windows VHF under their respective Microsoft terms. [VHF interface](https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/virtual-hid-framework--vhf-) · [HID Usage Tables](https://usb.org/hid)
