/* The SSDT OP8TREE1 (OEM revision 3) that the IN2010 boot image adds to the firmware tables: the TREE device, GPU0's _DEP
 * on PEP0 (so the GPU starts after op8pep), and \_SB.PEP0.OPPM = 1. op8pep hands CPU0-7 to Windows PPM only when
 * OPPM is 1 (PEP_CpuPpm.inc). The image builder that patches it into the boot image is not part of this repository. */
DefinitionBlock ("", "SSDT", 2, "OP8MU ", "OP8TREE1", 0x00000003)
{
    External (\_SB.GPU0, DeviceObj)
    External (\_SB.PEP0, DeviceObj)

    Scope (\_SB)
    {
        Device (TREE)
        {
            Name (_HID, "QCOM2576")
            Name (_UID, Zero)
        }
    }

    Scope (\_SB.GPU0)
    {
        Name (_DEP, Package () { \_SB.PEP0 })
    }

    Scope (\_SB.PEP0)
    {
        Name (OPPM, One)
    }
}
