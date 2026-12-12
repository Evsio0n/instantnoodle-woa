/*
 * PepExtra.asl -- 12-11. RAM test images only (development image builder
 * --pep-extra); boot_a never carries it.
 *
 * \_SB.PEP8 (_HID OP8P2519, _UID 0) is a second PEP device for op8pep. Its methods forward to \_SB.PEP0, so op8pep
 * reads exactly what qcpep reads (PEPH, STND and the 12 G?MD packages STND lists, see PepSmmu.aml) and PEP0 itself
 * stays as it is.
 *
 * Why a second device: with PEP0 renamed to OP8P2519 (runs 1-5, bootq #2211-#2215) the devnode is new to Windows, and a
 * new devnode gets its driver only from the user-mode device install, which comes after the EL2 test image's 31 s
 * watchdog has already bitten (qcpep had no device, so the DSP drivers that pet the watchdog did not start in time).
 * With PEP0 left as QCOM2519 (qcpep and the DSP chain intact) the test boot lives, Windows installs op8pep on
 * ACPI\OP8P2519\0 once, and op8pep runs as a second PEP that declines every device (stage 1). Later images hide
 * PEP0 instead (--pep-hid=OP8X2519 --pep-smmu-nodep --pep-extra): op8pep then starts at boot on this same,
 * already-installed devnode and is the only PEP.
 *
 * No _CRS (stage 1 touches no hardware, and two devices must not claim PEP0's resources) and no _CID (machine.inf's
 * *PNP0D80 null driver must not match). The forwarding methods resolve \_SB.PEP0 when called, not at table load.
 *
 * OP8A (12-11 stage 2): Zero here. The image builder rewrites it to One (same length, checksum fixed) only when the image
 * also hides PEP0 (--pep-hid): op8pep owns devices (\_SB.GPU0, MMU0, MMU1) only when it is the only PEP and OP8A = 1,
 * so a coexistence image (PEP0 kept, qcpep running) can never get two owners for one device.
 */
DefinitionBlock ("", "SSDT", 2, "OP8PEP", "OP8PEPX ", 0x00000001)
{
    External (\_SB.PEP0.PEPH, MethodObj)
    External (\_SB.PEP0.STND, MethodObj)
    External (\_SB.PEP0.G0MD, MethodObj)
    External (\_SB.PEP0.G1MD, MethodObj)
    External (\_SB.PEP0.G2MD, MethodObj)
    External (\_SB.PEP0.G3MD, MethodObj)
    External (\_SB.PEP0.G4MD, MethodObj)
    External (\_SB.PEP0.G5MD, MethodObj)
    External (\_SB.PEP0.G6MD, MethodObj)
    External (\_SB.PEP0.G7MD, MethodObj)
    External (\_SB.PEP0.G8MD, MethodObj)
    External (\_SB.PEP0.G9MD, MethodObj)
    External (\_SB.PEP0.GKMD, MethodObj)
    External (\_SB.PEP0.GLMD, MethodObj)

    Scope (\_SB)
    {
        Device (PEP8)
        {
            Name (_HID, "OP8P2519")
            Name (_UID, Zero)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (OP8A, Zero)
            Method (PEPH, 0, NotSerialized) { Return (\_SB.PEP0.PEPH ()) }
            Method (STND, 0, NotSerialized) { Return (\_SB.PEP0.STND ()) }
            Method (G0MD, 0, NotSerialized) { Return (\_SB.PEP0.G0MD ()) }
            Method (G1MD, 0, NotSerialized) { Return (\_SB.PEP0.G1MD ()) }
            Method (G2MD, 0, NotSerialized) { Return (\_SB.PEP0.G2MD ()) }
            Method (G3MD, 0, NotSerialized) { Return (\_SB.PEP0.G3MD ()) }
            Method (G4MD, 0, NotSerialized) { Return (\_SB.PEP0.G4MD ()) }
            Method (G5MD, 0, NotSerialized) { Return (\_SB.PEP0.G5MD ()) }
            Method (G6MD, 0, NotSerialized) { Return (\_SB.PEP0.G6MD ()) }
            Method (G7MD, 0, NotSerialized) { Return (\_SB.PEP0.G7MD ()) }
            Method (G8MD, 0, NotSerialized) { Return (\_SB.PEP0.G8MD ()) }
            Method (G9MD, 0, NotSerialized) { Return (\_SB.PEP0.G9MD ()) }
            Method (GKMD, 0, NotSerialized) { Return (\_SB.PEP0.GKMD ()) }
            Method (GLMD, 0, NotSerialized) { Return (\_SB.PEP0.GLMD ()) }
        }
    }
}
