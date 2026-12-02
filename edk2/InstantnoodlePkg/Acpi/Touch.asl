// SPDX-License-Identifier: MIT
DefinitionBlock ("", "SSDT", 2, "OP8MU ", "SY771HID", 1)
{
    Scope (\_SB)
    {
        Device (OTCH)
        {
            Name (_HID, "OPN0771")
            Name (_UID, One)
            Name (_DDN, "OnePlus 8 Samsung SY771 Touchscreen")
            Name (_CRS, ResourceTemplate ()
            {
                // GPIO36 SDA, GPIO37 SCL, GPIO39 active-low input.
                Memory32Fixed (ReadWrite, 0x0F524000, 8)
                Memory32Fixed (ReadWrite, 0x0F525000, 8)
                Memory32Fixed (ReadOnly,  0x0F527004, 4)
            })
        }
    }
}
