# QCA6390 Bluetooth transport

Firmware must power the QCA6390, load its firmware and configure the QUP0 SE6 UART. [Transport.asl](../../../firmware/acpi/bluetooth/Transport.asl) exposes `ACPI\OPN0639`. The KMDF driver checks the UART address (`0x00998000`) and length (`0x4000`) before mapping it. It accepts no registry settings.

[src/op8_bt.c](src/op8_bt.c) creates a child for the Windows Bluetooth stack. It sends H4 commands and ACL packets, queues events and incoming ACL packets separately, and handles in-band sleep and wake bytes. It advertises SCO bypass and carries no SCO audio over UART.

Polling normally uses a 1 ms timer. After a sleep indication (`0xFE`) and three quiet polls, the driver selects a 20 ms timer with 10 ms tolerance. Receiving data during a poll resets the quiet count. A host write can cancel the idle timer to catch the reply.

[src/handshake.c](src/handshake.c) takes a snapshot about every five seconds and on poll failure. It writes `Op8HciStartup` on change and `Op8BtPollV1` at most once per minute to the device key. [src/handshake.h](src/handshake.h) declares the shared transport context and snapshot function.

## Build

Install Visual Studio 2022 with ARM64 C/C++ tools and the matching Microsoft Windows SDK and WDK (10.0.26100.0 with KMDF 1.15). Run the build from a Developer Command Prompt in this directory.

```cmd
msbuild Op8Bt.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

The project builds the unsigned SYS. The hardware INF is Op8Bt.inf. Catalog generation and distribution signing belong to the package maintainer. Compile Transport.asl with ACPICA iASL when integrating the table with board firmware.

Original board code, MIT. [Microsoft Bluetooth serial HCI interface](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/bthxddi/)
