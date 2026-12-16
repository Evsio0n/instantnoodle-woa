/* 2026-12-14:
 * Desktop RAM only. Extend the existing PEP0; no new device, resource or dependency. */
DefinitionBlock ("", "SSDT", 2, "OP8PEP", "OP8DESK0", 1)
{
    External (\_SB.PEP0, DeviceObj)
    Scope (\_SB.PEP0)
    {
        Name (OP8A, One)
    }
}
