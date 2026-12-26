# Mu-Silicium board components for OnePlus 8 IN2010

For the Windows graphics namespace, see the [ACPI inventory](acpi-inventory.md), [GPU0 SSDT build](gpu/README.md), and [combined PEP/SMMU SSDT build](pep/README.md). These use separate offline build commands.

This directory builds an AArch64 EDK II library, a touchscreen SSDT, a PCI root-resource SSDT and an MCFG table. The library and tables need integration into an existing IN2010 firmware build before they can be used on the phone. These original components use the repository's [MIT license](../LICENSE).

## Source baseline and hardware history

[UPSTREAM](UPSTREAM) pins Project Silicium's repository and the exact commit reported by the checkout used to build the experimental firmware. The same commit appears in the [historical IN2010 board port's BASE](https://github.com/Evsio0n/instantnoodle-xnu/blob/7ae24f503c7ae87a873f5dcb62c4a44269bb5ef7/uefi/BASE). That older port supplies the historical platform context. Its boot-manager changes target XNU. Windows development used an IN2010 FV, a separate board handoff and a RAM boot wrapper. The platform's full DSC/FDF, OEM DXEs, device tree and Windows boot wrapper are outside the scope of this component build.

The Windows desktop test in round 132 established the board's SY771 power-on, ID and input path. The PCIe integration in round 1293 enumerated the root port and QCA6390 endpoint. Later DMA/coherency, driver and board-data work led to a functioning Wi-Fi link in round 1313. The source release retains the touch wire protocol and the PCI resources established by those tests. The touch power provider is a platform-supplied callback. The PCI resource table is a new description of the measured windows; firmware-specific control methods from the experimental table are omitted. The released subset has passed offline build and table evaluation. Its integration into a fresh phone image still needs testing.

## Build the components

Use Clang targeting AArch64 Windows COFF, llvm-ar, Python 3 and ACPICA iasl. Fetch the pinned Mu source in a separate directory and initialize the basecore submodule for the build headers. Run the commands from this directory.

```sh
git clone https://github.com/Project-Silicium/Mu-Silicium.git Mu-Silicium
git -C Mu-Silicium checkout --detach e51cd877e31c8fbb322032dc4cb6715e83d25ad3
git -C Mu-Silicium submodule update --init Mu_Basecore
./build.sh ./Mu-Silicium ./build
```

The outputs are `Sy771Handoff.lib`, `Touch.aml`, `Pcie0Resources.aml` and `Mcfg.aml`, plus compiler intermediates. The archive is a firmware library; its consumer links the EDK II IoLib and TimerLib instances. No boot image is produced. To build through EDK II, put this directory on PACKAGES_PATH so that InstantnoodlePkg is visible, then map the library class in the platform DSC:

```ini
[LibraryClasses.AARCH64]
  Sy771HandoffLib|InstantnoodlePkg/Library/Sy771HandoffLib/Sy771HandoffLib.inf
```

Add `InstantnoodlePkg/InstantnoodlePkg.dec` to the caller INF's `[Packages]` and `Sy771HandoffLib` to its `[LibraryClasses]`. Include `<Library/Sy771HandoffLib.h>`.

## Touch handoff

Call `In2010PrepareTouch (EnableTouchPower)` once from board initialization while boot services are available. Implement the callback with the board's power provider. The validated IN2010 rails are LDOC1 (1.8 V) and LDOA13 (3.008 V); the provider must honor sequencing, rail settling and shared ownership. The library asserts GPIO38 reset before invoking the callback, uses open-drain GPIO36/37 at seven-bit address 0x48, checks the controller ID AC 37 71 and enables touch sensing. It stops accessing the event FIFO before OS handoff. An error return leaves table publication to the caller; the platform owns power cleanup.

After success, install the compiled Touch.aml once through EFI_ACPI_TABLE_PROTOCOL.InstallAcpiTable, provided no existing table exposes the same device. The OS client receives two MMIO pin ranges and the GPIO39 input level. The descriptor matches the board-specific OPN0771 software-I²C client. A generic HID-over-I²C stack requires a different contract.

## PCIe0 and ECAM

The qualified host used segment 0, root bus 0 and subordinate bus 1. The root port's DBI window is at 0x60000000. The iATU maps downstream configuration at 0x60100000 and the memory aperture at 0x60300000 through 0x63FFFFFF. The resource table declares coherent access and INTx routing through GSIV 0xB5–0xB8. MCFG describes the two configuration buses and includes an ACPI checksum.

[Op8Pkg/Library/Op8WifiLink](Op8Pkg/Library/Op8WifiLink/Pcie0Hold.c) is the development phone's implementation of this link, and [Op8ModemDxe](Op8Pkg/README.md#数据机与-wi-fi-的连接) does the same for the modem on segment 2.

Keep table installation in the board's existing host-bridge initialization. Check for an existing PCI0 namespace device and an existing segment 0 MCFG allocation first; any merge with a platform-wide MCFG must preserve other segments. The platform must own the relevant clocks and rails, configure the PHY, establish link and ECAM/iATU mapping, and provide working interrupt routing and coherent, isolated DMA translation. Validate root port 17CB:010B and endpoint 17CB:1101 (subsystem 17CB:0108) using the platform's normal PCI stack before using its resources. These tables implement resource description only. The full on-device image had additional PCI ownership policy, WLAN firmware, endpoint calibration and OS driver configuration.

## Verification

Both SSDTs compiled with iasl 20230628 with zero errors. On the pinned Mu header tree Clang produced an AArch64 COFF object and llvm-ar created its library archive. ACPICA acpiexec evaluated `\_SB.OTCH._HID` as OPN0771 and `\_SB.PCI0._PRT` as four INTx routes. The generated MCFG has 60 bytes, a zero 8-bit checksum and a segment-zero allocation spanning buses 0–1. To inspect the tables locally:

```sh
acpiexec -b 'evaluate _SB.OTCH._HID; evaluate _SB.PCI0._CRS; evaluate _SB.PCI0._PRT' build/Touch.aml build/Pcie0Resources.aml
```
