// SPDX-License-Identifier: MIT
// PCIe2 root complex for Windows: PCI segment 2, bus 0 = root port, bus 1 = the Snapdragon X55 modem.
// Compiled with iasl 20230628 this is modemRoot in Pcie2Tables.inc (build.sh checks it).
// _OSC gives Windows no native PCIe feature: power, hot-plug and error reporting stay as the firmware left them.
DefinitionBlock ("", "SSDT", 2, "OP8   ", "OP8PCIE2", 0x00000001)
{
    Scope (\_SB)
    {
        Device (PCI2)
        {
            Name (_HID, EisaId ("PNP0A08"))
            Name (_CID, EisaId ("PNP0A03"))
            Name (_UID, 0x02)
            Name (_SEG, 0x02)
            Name (_BBN, Zero)
            Name (_CCA, One)
            Name (_PRT, Package (0x04)          // INTA..INTD: SPI 290, 415, 416, 417 of the device tree, plus 32
            {
                Package (0x04) { 0xFFFF, Zero, Zero, 0x0142 },
                Package (0x04) { 0xFFFF, One, Zero, 0x01BF },
                Package (0x04) { 0xFFFF, 0x02, Zero, 0x01C0 },
                Package (0x04) { 0xFFFF, 0x03, Zero, 0x01C1 }
            })
            Name (_CRS, ResourceTemplate ()
            {
                WordBusNumber (ResourceProducer, MinFixed, MaxFixed, PosDecode,
                    0x0000, 0x0000, 0x0001, 0x0000, 0x0002)
                DWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed, NonCacheable, ReadWrite,
                    0x00000000, 0x64300000, 0x67FFFFFF, 0x00000000, 0x03D00000)
            })
            Method (_OSC, 4, Serialized)
            {
                If ((SizeOf (Arg3) < 0x04))
                {
                    Return (Buffer (0x04) { 0x02, 0x00, 0x00, 0x00 })
                }
                CreateDWordField (Arg3, Zero, STS0)
                If ((Arg0 != ToUUID ("33db4d5b-1ff7-401c-9657-7441c03dd766")))
                {
                    STS0 |= 0x04
                    Return (Arg3)
                }
                If ((Arg1 != One))
                {
                    STS0 |= 0x08
                }
                If (((Arg2 != 0x03) || (SizeOf (Arg3) < 0x0C)))
                {
                    STS0 |= 0x02
                    Return (Arg3)
                }
                CreateDWordField (Arg3, 0x08, CTL0)
                If (CTL0)
                {
                    CTL0 = Zero
                    STS0 |= 0x10
                }
                Return (Arg3)
            }
            Device (RP00)
            {
                Name (_ADR, Zero)
            }
        }
    }
}
