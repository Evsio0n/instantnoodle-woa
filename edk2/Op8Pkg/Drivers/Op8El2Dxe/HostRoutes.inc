/** @file
  HostRoutes.inc -- APPS SMMU routes for two bus masters that Windows drives directly at EL2 (QHEE_EL2_HOST_STREAMS).
  Included at the end of StreamRoutes.c, after VenusRoute.inc (it uses that file's helpers QheeRead32, QheeTmpMap,
  QheeTmpUnmapAll, QheeDeviceAttrIndex, QheeSmmuClean, QheeDspOverlap and the generated Op8DtStreams.h).

  Why.  At EL2 nobody but this firmware writes APPS SMMU stream entries; the Windows drivers only check them.
    bit 4  USB0: the USB-C port's controller (SID 0).  UEFI's own SID 0 entry is dropped at EBS with the rest (Smmu.c).
           With this entry op8usb finds SID 0 already routed.
    bit 5  PCI2: PCIe2, the Snapdragon X55 modem (SID 0x1D00 root port, 0x1D01 endpoint 01:00.0).  Op8ModemDxe brings the
           link up.
  In Windows sCR0.USFCFG is set (Smmu.c clears it at EBS, qcsmmu8250 sets it again), so an unmatched stream faults and
  without an entry the controller's first DMA fails.

  DMA safety.  Nothing new can write into Windows memory because of the USB entry: the controller is halted before and after
  the EBS handlers (UsbProbe.c: DCTL.RUN_STOP 0).  The modem cannot master the bus before Windows sets PCI_COMMAND.BME
  (Op8ModemDxe checks it is 0).

  The bank.  One bank for both, M = 0 (stage 1 off), with the attributes forced to Normal write-back, inner shareable:
  SCTLR 0x009F0000 (MTCFG, MemAttr 0xF, SHCFG 2) and GR1 CBAR 0x0001F300 (S1 translate / S2 bypass, BPSHCFG
  non-shareable, MemAttr write-back), the values Library/Op8WifiLink/Pcie0Hold.c gives the Wi-Fi bank at EL2.  They are
  needed because Windows treats both masters as coherent (PCI2 _CCA 1).

  Rules, as StreamRoutes.c: SMR index from min(NUMSMRG, 128) - 2 down to 64 and bank from 61 down to 57 (qcsmmu8250
  imports a firmware-left entry only below 128 / 64); a bank is free when its CBAR reads 0x00020000 and no valid S2CR
  names it.  It runs last, so the DSP and video routes are already in place and nothing here can refuse them.  Each
  owner is all or nothing: if one of its streams overlaps a valid SMR, or there are too few free slots, none of that
  owner's entries stays; the other owner is not affected.  Every write is read back: the bank must
  have M 0 and the bypass type, the S2CR must name the bank before the SMR is made valid, and the SMR must read back as
  written; otherwise this owner's entries are taken back and none is counted.

  A refused PCI2 owner leaves PCI2 in ACPI (the tables are with the OS loader by now).  The link is not put in reset here:
  Windows would read the configuration space of a dead link.  The modem has no bus mastering until a Windows driver turns it
  on, and that driver has to check the route first, as op8usb does for SID 0.

  Record 'HRT1' (OP8_REC_HRT1_BASE, 32 words, pre-filled 0xDEADDEAD, cleaned to DRAM):
    [0] 'HRT1'  [1] decision  [2] switch bits  [3] bank  [4] SCTLR readback  [5] GR1 CBAR readback
    [6] owners' bits routed  [7] owners' bits refused  [8] OP8_DT_STREAMS_SOURCE_SHA32  [9] entries written
    [10] sGFSR  [11] OP8_REC_DONE  [12..15] unwritten
    [16 + 4 k] status << 24 | slot << 16 | SID   [+1] owner tag   [+2] SMR readback   [+3] S2CR readback  (k < 4)
      status: 1 written; 2 not written, a stream of this owner overlaps the valid SMR in [23:16]; 3 not written, too few
      free slots for this owner; 4 the bank, the S2CR or the SMR did not read back.  [6] and [7] are the result: when [7] has
      the owner's bit, its entries with status 1 were taken back and its later streams carry the status of the failed one
    decisions: 0 entered; 1 ID registers refused; 2 no free bank; 3 GR1 or bank page not mapped; 4 nothing to write
      (every owner refused); 6 done (see [6], [7]).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#if QHEE_EL2_HOST_STREAMS

 #if (QHEE_EL2_HOST_STREAMS & ~0x30)
  #error QHEE_EL2_HOST_STREAMS takes bit 4 (USB0) and bit 5 (PCI2) only
 #endif

#define QHEE_HOST_ENTRIES     4U
#define QHEE_HOST_BANK_TOP    61U
#define QHEE_HOST_BANK_LOW    57U
#define QHEE_HOST_SLOT_FLOOR  64U
#define QHEE_HOST_QC_SMRS     128U                     // qcsmmu8250 imports valid SMRs below 128 only
#define QHEE_HOST_QC_CBS      64U                      // and banks below 64
#define QHEE_HOST_SCTLR       0x009F0000U              // M 0; MTCFG, MemAttr outer/inner write-back, SHCFG inner
#define QHEE_HOST_CBAR        0x0001F300U              // S1 translate / S2 bypass, BPSHCFG non-shareable, MemAttr WB
#define QHEE_HOST_CBAR_FREE   0x00020000U              // an unused bank at EL2

STATIC_ASSERT (QHEE_HOST_SLOT_FLOOR == 64U && QHEE_HOST_QC_SMRS == 128U, "Hdr[12] is the word of slots 64..127");
STATIC_ASSERT (QHEE_HOST_BANK_TOP < QHEE_HOST_QC_CBS, "host bank below qcsmmu8250's 64");
#define QHEE_HOST_SMR(d)      (0x80000000U | ((UINT32)(d)->Mask << 16) | (UINT32)(d)->Sid)   // both fit 15 bits (op8streams.py)

STATIC_ASSERT (OP8_DT_STREAMS_COUNT - 4U <= QHEE_HOST_ENTRIES, "host entries fit the record (4 table entries are StreamRoutes.c's)");
STATIC_ASSERT (OP8_REC_HRT1_SIZE == 4U * (16U + 4U * QHEE_HOST_ENTRIES), "HRT1 record size");

STATIC
VOID
QheeHostFinish (
  IN volatile UINT32  *Out,
  IN UINT32           Decision
  )
{
  Out[1]  = Decision;
  Out[10] = QheeRead32 (QHEE_SMMU_GR0 + 0x48);         // sGFSR
  Out[11] = OP8_REC_DONE;
  QheeSmmuClean (OP8_REC_HRT1_BASE, OP8_REC_HRT1_BASE + OP8_REC_HRT1_SIZE);
}

VOID
QheeEl2HostRoutes (
  VOID
  )
{
  CONST OP8_DT_STREAM  *Dt;
  volatile UINT32      *Gr0;
  volatile UINT32      *Gr1;
  volatile UINT32      *Reg;
  volatile UINT32      *Out;
  volatile UINT32      *Ent;
  volatile UINT64      *Hdr;
  UINT32               Idr0;
  UINT32               Idr1;
  UINT32               Num;
  UINT32               Index;
  UINT32               Other;
  UINT32               Owner;
  UINT32               Good;
  UINT32               Status;
  UINT32               Where;
  UINT32               Slot;
  UINT32               First;
  UINT32               Bank;
  UINT32               Attr;
  UINT32               OldSctlr;
  UINT64               Page;
  BOOLEAN              Routed;

  if (!Op8IsEl2 ()) {                                  // under QHEE op8usb / Pcie0Hold.c own these routes
    return;
  }

  Gr0 = (volatile UINT32 *)(UINTN)QHEE_SMMU_GR0;
  Out = (volatile UINT32 *)(UINTN)OP8_REC_HRT1_BASE;
  Hdr = (volatile UINT64 *)(UINTN)OP8_REC_SMMUEBS_BASE;
  for (Index = 0; Index < OP8_REC_HRT1_SIZE / 4U; Index++) {
    Out[Index] = OP8_REC_UNWRITTEN;
  }

  Out[0] = OP8_REC_HRT1_TAG;
  Out[2] = QHEE_EL2_HOST_STREAMS;
  Out[6] = 0;
  Out[7] = 0;
  Out[8] = OP8_DT_STREAMS_SOURCE_SHA32;
  Out[9] = 0;

  Idr0 = Gr0[0x20 / 4];
  Idr1 = Gr0[0x24 / 4];
  Num  = Idr0 & 0xFF;
  if (Num > QHEE_SMMU_MAX_SMR) {
    Num = QHEE_SMMU_MAX_SMR;
  }

  // stream matching (sIDR0.SMS), 15-bit SMRs (sCR0.EXIDENABLE clear), groups and banks present (StreamRoutes.c)
  if ((Idr0 == 0xFFFFFFFFU) || ((Idr0 & BIT27) == 0) || ((Gr0[0x00 / 4] & BIT3) != 0) ||
      (Num <= QHEE_HOST_SLOT_FLOOR + 2U) || ((Idr1 & 0xFF) <= QHEE_HOST_BANK_TOP))
  {
    QheeHostFinish (Out, 1);
    return;
  }

  //
  // 1. The bank (StreamRoutes.c step 2).
  //
  Page = ((Idr1 & BIT31) != 0) ? 0x10000ULL : 0x1000ULL;
  Gr1  = Gr0 + (Page / 4);
  Attr = QheeDeviceAttrIndex ();
  if (QheeTmpMap (QHEE_SMMU_GR0 + Page, Attr) == 0) {
    QheeHostFinish (Out, 3);
    return;
  }

  Bank = 0;
  for (Index = QHEE_HOST_BANK_TOP; (Index >= QHEE_HOST_BANK_LOW) && (Bank == 0); Index--) {
    Routed = (BOOLEAN)(Gr1[Index] != QHEE_HOST_CBAR_FREE);
    for (Other = 0; Other < Num; Other++) {
      if (((Gr0[(0x800 / 4) + Other] & 0x80000000U) != 0) && ((Gr0[(0xC00 / 4) + Other] & 0x300FFU) == Index)) {
        Routed = TRUE;
      }
    }

    if (!Routed) {
      Bank = Index;
    }
  }

  Reg = (volatile UINT32 *)(UINTN)(QHEE_SMMU_GR0 + Page * (2ULL << ((Idr1 >> 28) & 7)) + Page * Bank);
  if ((Bank == 0) || (QheeTmpMap ((UINT64)(UINTN)Reg, Attr) == 0)) {
    QheeTmpUnmapAll ();
    QheeHostFinish (Out, (Bank == 0) ? 2 : 3);
    return;
  }

  OldSctlr  = Reg[0];
  Reg[0]    = QHEE_HOST_SCTLR;
  Gr1[Bank] = QHEE_HOST_CBAR;
  __asm__ volatile ("dsb sy" ::: "memory");

  //
  // 2. Each owner: one stream after the other is checked, written and read back; if one fails, the whole owner is taken back.
  //
  Good = (((Reg[0] & 1) == 0) && ((Gr1[Bank] & 0x30000U) == 0x10000U)) ? 1 : 4;   // the bank took its values
  Ent  = Out + 16;
  Slot = ((Num < QHEE_HOST_QC_SMRS) ? Num : QHEE_HOST_QC_SMRS) - 1U;   // free slots from here downwards; the top one stays free
  for (Owner = BIT4; Owner <= BIT5; Owner <<= 1) {
    if ((Owner & QHEE_EL2_HOST_STREAMS) == 0) {
      continue;
    }

    Status = Good;
    First  = Slot;
    for (Dt = mOp8DtStreams; Dt < mOp8DtStreams + OP8_DT_STREAMS_COUNT; Dt++) {
      if ((Dt->Bit & Owner) == 0) {
        continue;
      }

      Where = 0;
      if (Status == 1) {
        Where = QheeDspOverlap (Gr0, Num, QHEE_HOST_SMR (Dt));
        if (Where != 0xFFFFFFFFU) {
          Status = 2;
        } else {
          while ((Slot > QHEE_HOST_SLOT_FLOOR) && ((Gr0[(0x800 / 4) + Slot - 1] & 0x80000000U) != 0)) {
            Slot--;
          }

          Where = 0;
          if (Slot == QHEE_HOST_SLOT_FLOOR) {
            Status = 3;
          } else {
            Slot--;
            Where = Slot;
            Gr0[(0xC00 / 4) + Slot] = Bank;                // S2CR: TYPE translate, CBNDX bank
            __asm__ volatile ("dsb sy" ::: "memory");
            if ((Gr0[(0xC00 / 4) + Slot] & 0x300FFU) == Bank) {
              Gr0[(0x800 / 4) + Slot] = QHEE_HOST_SMR (Dt);   // the SMR last, and only over a good S2CR
              __asm__ volatile ("dsb sy\n isb" ::: "memory");
            }

            Ent[2] = Gr0[(0x800 / 4) + Slot];
            Ent[3] = Gr0[(0xC00 / 4) + Slot];
            if (Ent[2] != QHEE_HOST_SMR (Dt)) {
              Status = 4;
            }
          }
        }
      }

      Ent[0] = (Status << 24) | (Where << 16) | Dt->Sid;
      Ent[1] = Dt->Owner;
      Ent   += 4;
    }

    Out[(Status == 1) ? 6 : 7] |= Owner;
    for (Index = Slot; Index < First; Index++) {         // this owner's slots are the ones that name the bank
      if ((Gr0[(0xC00 / 4) + Index] & 0x300FFU) != Bank) {
        continue;
      }

      if (Status == 1) {
        Out[9]++;
        Hdr[12] |= 1ULL << (Index & 63);                 // EBS record: an SMR Windows starts with
        Hdr[4]++;
      } else {
        Gr0[(0x800 / 4) + Index] = 0;                    // taken back
      }
    }
  }

  QheeSmmuClean (OP8_REC_SMMUEBS_BASE, OP8_REC_SMMUEBS_BASE + 0x80ULL);
  if (Out[9] == 0) {                                   // nothing names the bank: leave it as found
    Gr1[Bank] = QHEE_HOST_CBAR_FREE;
    Reg[0]    = OldSctlr;
    __asm__ volatile ("dsb sy\n isb" ::: "memory");
  }

  Out[3] = Bank;
  Out[4] = Reg[0];
  Out[5] = Gr1[Bank];
  QheeTmpUnmapAll ();
  QheeHostFinish (Out, (Out[9] != 0) ? 6 : 4);
}

#endif
