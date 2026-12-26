/* SPDX-License-Identifier: MIT */
/*
 * SSDT that the IN2010 boot image adds to the firmware's ACPI tables:
 *
 *   GPU0._DEP    GPU0 depends on PEP0, so qcdx starts after op8pep
 *   PEP0.OPPM    1 = op8pep gives Windows the processor performance states (drivers/power/op8pep/src/cpu/cpu_ppm.c)
 *   TREE         the device (QCOM2576) that Qualcomm's tree driver binds to
 *
 * A fourth object, PEP0.OP8A, is optional: 0 keeps op8pep from acting as the PEP (drivers/power/op8pep/src/feature.c).
 */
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
