// SPDX-License-Identifier: MIT
// Resource-only declaration. Publish only after the platform has completed
// the link, iATU, interrupt and DMA handoff described in README.md.
// Op8Pkg/Drivers/Op8ModemDxe waits for this OEM Table ID.
DefinitionBlock ("", "SSDT", 2, "OP8MU ", "OP8PCIE0", 1)
{
    Scope (\_SB)
    {
        Device (PCI0)
        {
            Name (_HID, EisaId ("PNP0A08"))
            Name (_CID, EisaId ("PNP0A03"))
            Name (_SEG, Zero)
            Name (_BBN, Zero)
            Name (_UID, Zero)
            Name (_CCA, One)
            Name (_CRS, ResourceTemplate ()
            {
                WordBusNumber (ResourceProducer, MinFixed, MaxFixed, PosDecode,
                    0, 0, 1, 0, 2)
                DWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed, NonCacheable, ReadWrite,
                    0, 0x60300000, 0x63FFFFFF, 0, 0x03D00000)
            })
            Name (_PRT, Package ()
            {
                Package () {0xFFFF, 0, Zero, 0xB5},
                Package () {0xFFFF, 1, Zero, 0xB6},
                Package () {0xFFFF, 2, Zero, 0xB7},
                Package () {0xFFFF, 3, Zero, 0xB8}
            })
        }
    }
}
