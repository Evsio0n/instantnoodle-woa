// SPDX-License-Identifier: MIT
// Example ONLY. Firmware must supply ADQF() only when the AUDIO requester is
// mapped by this exact namespace path and the platform meets README.md.
DefinitionBlock ("", "SSDT", 2, "OP8MU ", "AUDREQ  ", 1)
{
    External (\_SB.ADQF, MethodObj)
    Scope (\_SB)
    {
        Device (ARQ0)
        {
            Name (_HID, "OPN0D01")
            Name (_UID, Zero)
            Method (_STA, 0, Serialized)
            {
                If (CondRefOf (\_SB.ADQF))
                {
                    If (\_SB.ADQF () == One) { Return (0x0F) }
                }
                Return (Zero)
            }
        }
    }
}
