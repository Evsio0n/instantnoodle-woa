# IN2010 PEP0 + apps / GPU SMMU SSDT

This reconstructs the combined OP8GMU1 template in the PCIe0 desktop development firmware. Despite its historical OEM table ID, it contains PEP0 and **both** MMU0 and MMU1. The independent [SMMU source](../smmu/) is used as an input. Installing its standalone SSDT in addition to this combined table would duplicate device objects.

## Rebuild

Use Python 3 and ACPICA iASL 20230628. Supply the [pinned Kona MTP DSDT](https://github.com/WOA-Project/acpi_oem_qcom_common/blob/7bbefedc484d5c9e3296e4b47bd145cc45c18bcd/8250/src/DSDT_8250_MTP.dsl). The generator checks its SHA-256, extracts the reference resource, topology, INTR and regulator declarations locally, and combines them with the IN2010 changes.

```sh
python3 firmware/acpi/pep/generate_pep.py /path/to/DSDT_8250_MTP.dsl build/pep
```

Use a fresh output directory on each run. The board recipe selects 34 HLOS regulator names, retains the reference range descriptions, and applies the board IRQ trigger change. STND names 12 GPU power methods. The graphics component describes the CX footswitch and the board clocks including the 200 MHz GMU clock. The remaining components retain their required state shapes. See also the [pipa platform power description](https://github.com/Project-Silicium/Silicium-ACPI) used as a topology reference. The generator's board-specific instructions are covered by this repository's license. The supplied reference and derived table retain the applicable upstream terms.

## Template identity and runtime fixup

The pre-publication table in the retained boot-1389 firmware is **20,850 bytes**, SHA-256 `0b27eda3c71f31122640465e89b4305c1f8ee122d716764de4e452148740ebe0`. The default build only emits `PepSmmu.template.aml` after validating its hash and checksum. An exported ASL is also available for inspection. For a different iASL, use `--source-only` and compare the resulting AML independently.

**Integration requirement.** PRLG is an OperationRegion for the development firmware's progress record. Its 64-bit address in this template is a sentinel (`0x5045505452414345`). Before installation the original publisher obtains the reserved marker allocation for that boot, binds PRLG to marker base + 0xe00, requires exactly one replacement and recomputes byte 9 of the ACPI header. The full 0x30-byte region must be valid, writable, reserved across the handoff, and owned by that platform. A production integration can instead omit the entire tracing region and its calls; doing so produces a different table. Do not load the unbound template into a live namespace.

The base DSDT supplies PSUB and SVMJ. PnP enumeration and AML equivalence cover the namespace; the platform must also supply power, clocks, GIC routing, IORT and the matching Windows drivers. The hash refers to the **template inside the firmware image**, before address substitution.
