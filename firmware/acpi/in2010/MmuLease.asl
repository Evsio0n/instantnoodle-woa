/* No owner by default. Publish once after HoldGpuPowerForWindows. */
DefinitionBlock ("", "SSDT", 2, "IN2010", "M1LEASE1", 1)
{
    External (\_SB.PEP0, DeviceObj)
    Scope (\_SB.PEP0)
    {
        //  Patched only with a successful dual vote.
        Method (RHV1, 0, Serialized)
        {
            Return (Buffer (0x28) {
                0x52,0x48,0x56,0x31,0x41,0x52,0x43,0x21,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
            })
        }
        //  DRV2 before the BDS fabric hold.
        Method (ARV1, 0, Serialized)
        {
            Return (Buffer (0x40) {
                0x41,0x52,0x56,0x31,0x50,0x52,0x45,0x21,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0
            })
        }
        //  Retained VideoCC state from this boot.
        Method (VCLK, 0, Serialized)
        {
            Return (Buffer (0x28) {
                0x56,0x43,0x4C,0x4B,0x41,0x52,0x43,0x21,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
            })
        }
        //  DRV2 scanout floor from this boot.
        Method (BWV1, 0, Serialized)
        {
            Return (Buffer (0x38) {
                0x42,0x57,0x56,0x31,0x42,0x43,0x4D,0x21,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
            })
        }
        //  Individually qualified DRV2 paths.
        Method (BWV2, 0, Serialized)
        {
            Return (Buffer (0x48) {
                0x42,0x57,0x56,0x32,0x42,0x43,0x4D,0x21,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
            })
        }
        //  Add the GPU TCU SH2 mapping.
        Method (BWV3, 0, Serialized)
        {
            Return (Buffer (0x50) {
                0x42,0x57,0x56,0x33,0x42,0x43,0x4D,0x21,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0
            })
        }
        //  DRV2 partition and SN11/CN0 floors.
        //  Only the three additional UFS paths.
        Method (UBV1, 0, Serialized)
        {
            Return (Buffer (0x40) {
                0x55,0x42,0x56,0x31,0x42,0x43,0x4D,0x21,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0
            })
        }
        Method (TCB1, 0, Serialized)
        {
            Return (Buffer (0x38) {
                0x54,0x43,0x42,0x31,0x44,0x52,0x56,0x21,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
            })
        }
        //  PON release interrupt, no TCS authorization.
        Method (PWV1, 0, Serialized)
        {
            Return (Buffer (0x18) {
                0x50,0x57,0x56,0x31,0x50,0x4F,0x4E,0x21,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
            })
        }
        //  XBL APSS active, sleep and wake minima.
        //  RSV2 includes the shared PCIe path.
        //  RSV3 adds LMX and LCX at the end.
        Method (RSV3, 0, Serialized)
        {
            Return (Buffer (0x0100) {
                0x52,0x53,0x56,0x33,0x44,0x52,0x56,0x21,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                0,0,0,0,0,0,0,0
            })
        }
        Method (M1OW, 0, Serialized) { Return (0x4D314C00) }
    }
}
