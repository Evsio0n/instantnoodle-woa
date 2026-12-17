# QCA6390 Bluetooth transport

Op8Bt is the IN2010 KMDF H4 transport. Firmware must initialize the controller, load the matching board firmware, configure QUP0 SE6 for UART and leave the controller powered. Transport.asl describes the child as ACPI OPN0639. The driver verifies the translated UART resource (0x00998000, length 0x4000) before mapping it. The HCI child uses the inbox Windows Bluetooth stack.

## Build

Install Visual Studio 2022 with ARM64 C/C++ tools and the matching Microsoft Windows SDK and WDK (the original build used 10.0.26100.0 with KMDF 1.15). From a Developer Command Prompt in this directory:

```cmd
msbuild Op8Bt.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

The project builds the unsigned SYS. The hardware INF is Op8Bt.inf. Catalog generation and distribution signing belong to the package maintainer. Compile Transport.asl with ACPICA iASL when integrating the table with board firmware.

On the original desktop, Windows enumerated Op8Bt, BthMini, RFCOMM and BthLEEnum, and Bluetooth file transfer worked. SCO audio uses the separate Q6 audio route. Check the firmware version, ACL transfers and sleep/resume independently on a new build.

Since 2026-12-15 the driver polls every 20 ms instead of every 1 ms while the controller is asleep and nothing arrives. Any byte in either direction goes back to the fast poll. Together with the same change in [op8slpi](../slpi/) this cut the system's wake-ups with the screen on and idle from 2004 to 452 per second.

Original board code, MIT. [Microsoft Bluetooth serial HCI interface](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/bthxddi/)
