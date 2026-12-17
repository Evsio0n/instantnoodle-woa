# IN2010 touch and buttons

## SY771 touch

The touch KMDF driver uses the Windows Virtual HID Framework. It checks the three translated resources from ACPI OPN0771, reads the Samsung controller and reports contacts in native portrait coordinates. Board firmware must initialize the touch controller and leave its GPIO36/37 two-wire interface with a single owner. Sy771.asl lists those pins and the GPIO39 event input.

Build with Visual Studio 2022, ARM64 tools and the Windows SDK/WDK. The original ABI uses KMDF 1.15 and VhfKm.lib:

```cmd
cd touch
msbuild Sy771.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

Sy771.inf is the parent package; Op8Vhf.inf is a separate optional child binding used by the development image where the inbox VHF child binding was unavailable. Windows supplies vhf and mshidkmdf. Catalogs and distribution signing are performed by the packager. Compile Sy771.asl with iASL for firmware integration. Validate a real down/move/up sequence, coordinate orientation, multiple contacts and D0 exit/entry.

## Volume and power buttons

BoardKeys.asl publishes the PNP0C0C power button and a board WMI query. The three source windows are PMIC Arbiter **observer** windows resolved by the firmware for the power button and the two volume inputs. Observer addresses must be resolved against the running firmware on the target board. The example include uses an enable mask of zero for offline compilation.

```cmd
cd buttons
copy Op8KeyResources.aslinc.example Op8KeyResources.aslinc
iasl -tc BoardKeys.asl
cl /nologo /std:c17 /W4 /O2 BoardKeys.c /link advapi32.lib setupapi.lib user32.lib
```

For integration supply the validated windows for PON (PPID 0x008), volume up (0x0c5) and volume down (0x0c6), plus their validated bit mask (bit 0 power, bit 1 up, bit 2 down). The parent SPMI namespace must support the board WMI provider. Merge its _WDG if it already contains WMI blocks. Preserve the existing board pull and polarity settings.

BoardKeys.exe runs under the service name OP8BoardKeys and publishes transient key state under the existing protected Program Files/OP8Board directory. The native GPIO button interface is preferred. The optional interactive `--desktop` mode handles volume transitions when the native interface is unavailable. The AML notifies Windows on debounced power release; the Windows power policy decides the action. Packaging must create the service directory with administrator-only write access and configure the service separately. Check both volume transitions and a single short power-button release; wake from deep sleep is a separate test.

## Waking with the power key

`power-key/PonWake.c` (ACPI OPN0B09) is the KMDF driver that lets a short press of the power key wake the phone from Modern Standby. It owns the PM8150 power-key channel of the SPMI arbiter while the device is started. A key release more than one second after the display went off is reported to Windows as user activity. Key and display events are counted in its parameters key. The ACPI device must publish the interrupt only after the firmware has checked the route; that table is not included here.

Build it with `python3 driver/build.py --wdk … PonWake`.

Original board implementations, MIT. The input service is trimmed to its key paths. This bundle does not contain the independent S6SY761 donor driver or Windows inbox binaries. [Microsoft VHF documentation](https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/virtual-hid-framework--vhf-)
