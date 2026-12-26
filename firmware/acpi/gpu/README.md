# Rebuild the IN2010 Windows GPU0 ACPI table

This is the GPU0 device definition used by the full-engines / panel-ROM / PCIe0 Windows desktop profile for IN2010, including its later untimed build. The historically named full-engines profile has four active engine entries in its final revision. Using the inputs below, the generated AML matches the template hash recorded by both firmware builds. The output contains material taken from the user's external inputs; keep it in a private build directory.

## Inputs

| Input | Version and identity |
| --- | --- |
| Kona MTP reference ASL | [8250/src/DSDT_8250_MTP.dsl at 7bbefed](https://github.com/WOA-Project/acpi_oem_qcom_common/blob/7bbefedc484d5c9e3296e4b47bd145cc45c18bcd/8250/src/DSDT_8250_MTP.dsl). Raw file SHA-256 `7f1fa976438265a7f1cfac7a896f157a48ede0d0a39eb81a89ef54f9a39262af`. Preserve line endings. |
| IN2010 panel description | Board-specific Samsung ANA6705 panel XML with the development profile's Windows EDID and physical dimensions. SHA-256 including one terminal NUL `4f0e93a8690fe96e5971575501d436a554b31378e04d17c001dd064de82f0b19`. Supply a matching file you have permission to use. A plain stock XBL panel description may require different Windows fields. |
| Tools | Python 3.9 or newer; ACPICA iASL and acpiexec. The reproducibility check uses ACPICA release 20230628. Compiler revisions are encoded in the ACPI header and may also change the AML encoding. |

## Generate and evaluate locally

Run from this directory. Choose a new output directory outside the source checkout.

```sh
python3 generate_gpu0.py --dsdt /path/to/DSDT_8250_MTP.dsl \
    --panel /path/to/OP8PanelAna6705.xml --out /path/to/private-build/gpu0
python3 check_gpu0.py /path/to/private-build/gpu0/GpuPnp-0d10.aml
```

The generator reads the caller's donor, retains its PMCL selectors and P007, substitutes the four active P004 states plus off, and removes the VIDEO package from ENGS while adjusting the package lengths. The 14 _CRS/RESI entries are positional pairs; the two PDC ranges follow the Windows resource-label order. The table supplies TMDT, REGR and the per-board XML through GPU0._ROM. The included Python contains the board map and original transformations. The external OEM methods and panel payload are inserted only during the private build.

## Verified identities

| Artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| GpuPnp.aml, compiled template with the revision marker | 37,678 | `b6f1abd5c405736cc64061110b2788883601b5d2a244844dedce7840b0f92a44` |
| GpuPnp-0d10.aml, applying the historical board revision and checksum fixup | 37,678 | `3f5f519515b506a0c2fe29065eb4d3894f7705d160c3567ba8c33378d712b19e` |

The first hash matches the original development manifest. The second is the **locally reproduced runtime form** using the firmware's recorded fixup procedure. Production firmware must qualify the board and GPU revision via its platform interfaces. Both files have a valid ACPI checksum.

ACPICA reports zero errors and one warning about the third argument to _ROM. The miniport's board contract includes a panel selector; the generic ACPI method specifies two arguments. This historical _ROM is retained here for byte-for-byte reconstruction with requests as used on the development system. The [independent panel generator](../../../drivers/display/qcdx/panel-rom.md) supplies explicit empty-read semantics for new integrations; substituting it changes the AML hash.

The test fixture supplies SOID 0x164, SIDV 0x20001 and SIDT 0, the board selectors normally published by the platform DSDT. Ten acpiexec evaluations cover _HRV, the four active engine entries, PMCL's 15 top-level elements and 12 components, five core rows and 11 bandwidth rows, all five RPMh tuples (256/192/128/64/0, both ACD words zero), a request clamped to 4096 bytes and a past-end NUL sentinel.

## Integration boundary

Firmware must publish a single GPU0 device after board identification, establish its power and clock handoff and provide the selected SMMU, PEP and microcode-loading paths. The Windows graphics stack and the platform DSDT are separate inputs. Byte equivalence here covers the GPU0 ACPI template, not a full firmware image, an installed Windows graphics driver, or a new on-device 3D regression. Video decode, HDR and brightness calibration have separate acceptance criteria.

## Brightness: GPU0.BLCP

[blcp.aslinc](blcp.aslinc) is an optional method for Device (GPU0). The panel XML selects DSI backlight control (BacklightType 3), and for that type the display driver asks ACPI for the brightness command through `GPU0.BLCP(level × 65535, millinits)`. Without the method it sends a one-byte DCS 51 write; the ANA6705 reads DBV as 11 bits in two bytes (high byte first), so the Windows slider goes bright, dark and bright again every few percent. BLCP returns one DCS long write `39 51 hi lo` with DBV = 16 + Arg0 × 2031 / 65535 (0x010 … 0x7FF, never 0, never HBM).

To use it, add `Include ("blcp.aslinc")` after `_ROM` inside `Device (GPU0)` of the generated ASL and compile it as usual. The hash-pinned template above stays unchanged; a table with BLCP has its own hash. ACPICA 20230628 compiles it with no new warnings, and acpiexec gives `39 51 00 10` for Arg0 0, `39 51 04 07` for 0x7FFF and `39 51 07 FF` for 0xFFFF.

On the development IN2010 (2026-12-11) the driver's DSI command buffer held `39 51 04 07` at 50 % and `39 51 04 1B` at 51 %, with no one-byte `15 51` packet left, and the owner saw the slider brighten monotonically from 0 to 100.
