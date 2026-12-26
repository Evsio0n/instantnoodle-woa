# IN2010 ADSP audio DMA requester

This KMDF function driver publishes a device interface on the board's **ACPI-enumerated audio DMA requester** so an ADSP backend ([client code](src/audio_dma.h)) can acquire the Windows DMA adapter for its physical device object. The provider has no I/O queue, user device name, IOCTL, MMIO or SMMU programming path. This is new integration code. Board enablement and physical playback through this Windows-managed DMA path remain unverified.

The [daily ADSP backend](../../drivers/audio/op8adsp/) does not use it: it relies on the firmware's route for stream 0x1801 and its own non-cached buffers. The backend variant that used this interface is in the history at commit `16380a1`.

## Firmware contract

The [example SSDT](acpi/AudioRequester.asl) uses `\_SB.ARQ0` and hardware ID `OPN0D01`. Its default status is absent. The platform supplies `\_SB.ADQF()` only after qualifying **all** of the following on the supported board configuration:

- The named component at this exact ACPI namespace path represents the actual audio DMA requester. The Windows HAL can resolve its IORT mapping through the correct IOMMU and hardware stream (board integration expects SID 0x1801) into an isolated audio DMA domain. Firmware also supplies the correct address limit and coherency attributes. Multiple identities for the same hardware stream require an explicit single-owner design.
- Windows owns this requester's DMA translation throughout the lease and the audio engine uses the logical addresses returned by its HAL adapter. The requester and any existing DSP, audio miniport or firmware drivers have agreed on resource ownership. An adapter acquisition alone cannot establish the hardware routing.
- The on-board requester stays powered and fixed while DSP DMA is active. Firmware/OS integration quiesces render and capture before any forced D-state transition, S0 low-power idle, Sx, restart or domain reassignment. A surprise removal or firmware reset must stop the DMA master at the platform before its mappings can disappear. The current lease supplies no asynchronous provider-to-consumer abort callback. For a platform that can lose or rebalance the domain without prior coordination, put the streaming engine and DMA ownership under the same real PnP device and integrate powered queues and EvtDeviceD0Exit before enabling audio.

The historical reference board places the audio device under a different namespace; its IORT entry does not qualify this example. Do not enumerate a ROOT surrogate or enable ADQF just because the board model matches. A platform-wide, verified IORT and power contract are prerequisites. There is no functional default for an unprovisioned system.

## Consumer and lifetime

The [consumer](src/audio_dma.h) requires exactly one enabled interface with GUID `{c46acff2-484e-4b5c-b90e-411d7ff81305}`. It opens the device for FILE_READ_DATA with IoGetDeviceObjectPointer, obtains a referenced base PDO, calls IoGetDmaAdapter, and allocates common buffers through that adapter. It keeps the file object until the stream is quiescent, both buffers are freed and the adapter is released. If shutdown cannot be confirmed the consumer must retain those resources until platform recovery.

The provider requires the ACPI enumerator, a kernel-mode opener, one lease and a read-only request without a subpath. The INF restricts device access to SYSTEM. A successful create holds a KMDF D0 idle reference and temporarily vetoes orderly stop/remove. Both references unwind on create failure and are released on **file close**, after the client's final file-object reference, rather than on handle cleanup. The device becomes unavailable for new leases at power down/removal. Windows system sleep and surprise removal can still occur despite an open file. The port must address these transitions at the platform boundary described above. [KMDF stop/remove contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdfdevice/nf-wdfdevice-wdfdevicesetstaticstopremove) · [DMA adapter acquisition](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/nf-wdm-iogetdmaadapter)

## Build and verification

Build with VS 2022 ARM64 tools and the Windows SDK/WDK, e.g.:

```cmd
msbuild Op8AudioDma.vcxproj /p:Configuration=Release /p:Platform=ARM64
iasl -tc acpi\AudioRequester.asl
```

Offline verification used WDK 10.0.26100.0 and KMDF 1.15 to compile and link an unsigned PE32+ ARM64 native driver. The resulting import table contained ntoskrnl.exe and WDFLDR.SYS. ACPICA 20230628 compiled the example with zero warnings; acpiexec evaluated _STA as 0 with no platform method and 0x0F with a synthetic qualifying method. This verifies the firmware gate behavior only.

On a qualified integration, verify resource identity, a successful exclusive kernel open and denial of both user and competing opens. Exercise orderly remove/rebalance with a lease open and after close. Check both render and capture transfers using only the HAL-supplied logical addresses, audio shutdown before releasing mappings, and the behavior for interrupted start/shutdown. Current publication verification does not include a real PDO lease, a Driver Verifier PnP/power run, hardware DMA or Sx recovery.

## Verify a captured IORT offline

```sh
python3 acpi/verify_board_iort.py /path/to/captured-IORT.bin
python3 -B acpi/test_board_iort.py -v
```

Supply the complete table obtained from the **running Windows system**, including the ACPI header. The verifier reads a file and reports the table SHA-256 and matched node offsets. It checks length, checksum, node and mapping bounds, exact ACPI requester name (including its equivalent padded NameSeg spelling), a single direct mapping to SID 0x1801, and an Arm MMU-500 or generic SMMUv2 at 0x15000000. A second requester mapping directly onto that stream is reported as a conflict. Other valid unrelated nodes may coexist. Exit status 1 indicates a failed check or unreadable input.

The captured desktop inventory on 2026-12-02 contained 17 ACPI tables and no IORT. This configuration has no table that passes the proposed requester contract. A structurally matching file would still require provenance from the active OS, a matching enumerated PDO, DMA isolation, power/lifetime qualification and actual HAL-managed transfers. The test fixtures exercise the parser in memory and are never installed.

[Measured board route, live Windows evidence and offline candidate build](acpi/board-binding.md).
