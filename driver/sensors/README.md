# IN2010 sensor reports for Windows

`op8sens.c` is the project's ARM64 KMDF/VHF consumer. It receives a fixed-size `OP8_SAMPLE` from a trusted kernel producer via `\Callback\Op8Sensors`, validates the sensor kind, converts fixed-point units and submits HID input reports for accelerometer, light, angular velocity and proximity. The magnetometer kind is reserved in the shared ABI. Proximity expresses near/far using nominal distances. The ALS payload supplies illuminance only, so the light sensor declares no colour fields, and it marks itself as the auto-brightness sensor (usage 0x4E2 in its feature report). The producer and the Android sensor registry are separate dependencies.

The descriptor in `descriptor.h` (1309 bytes) is the one the daily system uses, written out item by item with the usages of USB HID Usage Tables page 0x20. It follows the layout of Microsoft's "HID Sensors Usages" white paper; no Microsoft header is needed. The producer owns the payload until its synchronous callback returns at PASSIVE_LEVEL. There is no user-facing sample-injection IOCTL. The HID feature path checks the report ID and length.

Build in a VS 2022 Developer Command Prompt with ARM64 build tools and the Windows 11 SDK/WDK 10.0.26100.0:

```cmd
msbuild op8sens.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

`op8sens.inf` binds a provisioned ROOT\OP8SENS instance and requests the inbox VHF lower filter. Catalog and signing are separate packaging steps. The driver built with [../build.py](../build.py) is identical to the one on the phone: automatic rotation works, and Windows uses the light sensor for automatic brightness (2026-12-11).

Commit `16380a1` has an earlier public variant with a shorter descriptor and stricter checks on feature reports (report ID and selector range). That variant never ran on the phone.

Project source is MIT. Use the WDK and Windows VHF under their respective Microsoft terms. [VHF interface](https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/virtual-hid-framework--vhf-) · [HID Usage Tables](https://usb.org/hid)
