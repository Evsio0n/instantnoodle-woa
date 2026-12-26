# IN2010 touch and buttons

[build.py](../../tools/build.py) builds two KMDF drivers here, `Sy771` and `PonWake`. Neither reads driver-specific registry settings.

## SY771 touch

Firmware must initialize the controller and leave GPIO36/37 exclusively to the driver. [Sy771.asl](../../firmware/acpi/input/Sy771.asl) describes these pins and the active-low GPIO39 event line for `ACPI\OPN0771`. [sy771/src/sy771.c](sy771/src/sy771.c) checks the three memory resources and the controller ID. In D0 a one-shot timer polls again 8 ms after each poll finishes. A poll reads events when the line is low or every 32nd poll.

The VHF descriptor in [report.c](sy771/src/report.c) matches the packed frame in [report.h](sy771/src/report.h). It supports up to ten contacts in portrait coordinates (1080 × 2400). D0 exit stops polling, attempts to release the contacts and releases the bus.

Build with Visual Studio 2022, ARM64 tools, the Windows SDK/WDK, KMDF 1.15 and VhfKm.lib.

```cmd
cd drivers\input\sy771
msbuild Sy771.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

`Sy771.inf` installs the parent. `Op8Vhf.inf` is an optional binding for the VHF child when the inbox binding is unavailable. Windows supplies vhf and mshidkmdf. Compile `Sy771.asl` with iASL for firmware integration.

## Power key and volume keys

[ponwake/src/ponwake.c](ponwake/src/ponwake.c) expects `ACPI\OPN0B09` with the PM8150 PON channel at `0x0c6d0000` and raw interrupt 513. The matching SSDT is not in this repository. The driver handles releases at passive level. The same press also reaches Windows as an ACPI button event some 50 ms after the release, and that event turns a lit screen off. So the driver waits 250 ms after a release; if the display is still dark then, and had been dark for more than one second, it signals user activity and requests the display.

The volume keys are GPIO 6 and 7 of the PM8150 and share the SPMI arbiter's one interrupt with the power key, which is why Windows' own button driver cannot serve them. [volbus.c](ponwake/src/volbus.c) reads the pins, and [volhid.c](ponwake/src/volhid.c) reports them through a virtual HID consumer control (Volume Up, Volume Down). Windows repeats a held key.

The device key holds `PonWakePhase`, `PonWakeStatus` and `PonWakeIrqFlags`. The service `Parameters` key holds release, display and wake counts and `SxWakeStatus`. Failure to set Sx wake policy does not fail device addition.

Build from the repository root with `python3 tools/build.py --wdk "$WDK" PonWake`.

## Optional Windows button service

[boardkeys/src/boardkeys.c](boardkeys/src/boardkeys.c) implements the `OP8BoardKeys` user-mode service. It is outside `build.py`. PonWake replaces its volume part: do not run the `--desktop` process together with PonWake, or every press counts twice. The daily phone still runs the service, because its WMI query also raises the ACPI power-button event. It polls WMI, debounces key states and sends volume transitions through the GPIO button interface. It writes `C:\Program Files\OP8Board\buttons.state` for an optional `--desktop` process that uses `SendInput` when the native interface is unavailable. Create the directory with administrator-only write access and configure the service separately. The AML handles power-button release notifications.

BoardKeys.asl publishes the PNP0C0C power button and a board WMI query. The three source windows are PMIC Arbiter **observer** windows resolved by the firmware for the power button and the two volume inputs. Observer addresses must be resolved against the running firmware on the target board. The example include uses an enable mask of zero for offline compilation.

```cmd
cd firmware\acpi\input
copy Op8KeyResources.aslinc.example Op8KeyResources.aslinc
iasl -tc BoardKeys.asl
cd ..\..\..
cl /nologo /std:c17 /W4 /O2 boardkeys/src/boardkeys.c /link advapi32.lib setupapi.lib user32.lib
```

For integration supply the validated windows for PON (PPID 0x008), volume up (0x0c5) and volume down (0x0c6), plus their validated bit mask (bit 0 power, bit 1 up, bit 2 down). The parent SPMI namespace must support the board WMI provider. Merge its _WDG if it already contains WMI blocks. Preserve the existing board pull and polarity settings.

MIT. [Microsoft VHF documentation](https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/virtual-hid-framework--vhf-)
