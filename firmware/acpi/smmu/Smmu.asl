// SPDX-License-Identifier: MIT
DefinitionBlock ("", "SSDT", 2, "OP8MU ", "OP8SMMU ", 1)
{
    External (\_SB.PEP0, DeviceObj)
    External (\_SB.PSUB, StrObj)
    External (\_SB.SVMJ, IntObj)

    Scope (\_SB)
    {
        Include ("MMU0.aslinc")
        Include ("MMU1.aslinc")
    }
}
