/** @file
  StreamRoutes.c (DspStreams.c until , see the ""
  paragraph below): the EL2 stream routes our firmware builds in the APPS
  SMMU for Windows' DSP drivers at the end of ExitBootServices
  (QHEE_EL2_DSP_STREAMS, record 'DSPS').

  DspStreams.c: re-create QHEE's APPS SMMU stream-match entries for the sensor
  DSP (SLPI) and, when selected, the audio DSP (ADSP) at the end of
  ExitBootServices (QHEE_EL2_DSP_STREAMS, record 'DSPS').

  Written 2026-12-11 (開發記錄), modelled on UsbSid0.c.

  Why (開發記錄, 啟動工具 #2170, el2r6-base):
  at EL2 our Windows driver op8slpi gets to stage 18 (TZ PAS auth_and_reset
  for the SLPI returns 0) but the SLPI never signals (no SMP2P item 481, no
  GLINK), while at EL1 (under QHEE) it signals within 1 ms of stage 18.  At
  EL1 QHEE keeps its own stream-match entries for the SLPI in the APPS SMMU:
  in the table QheeEl2SmmuPrepare records (Smmu.c, 'SMMUE0' at 0xC0001600,
  also carried by ACPI 'QHE2'; decoded in el2gaps/qhee-smr-el2r6.txt):
      SMR 116 0x8000056B  SID 0x56B mask 0     S2CR 0x30000356  bank 86
      SMR 117 0x80200540  SID 0x540 mask 0x20  S2CR 0x30000356  bank 86
  (bank 86 is one of QHEE's own banks, >= 64).  QheeEl2SmmuHandoff drops
  every QHEE entry at EBS (51 of them, "dropQ 51"), these two included, and
  clears sCR0.USFCFG; about EBS+20 s qcsmmu8250 sets USFCFG again, so from
  then on a stream without an SMR faults.  op8slpi starts the SLPI later
  than that, so the SLPI's own streams have no way into memory.
  Hypothesis of : those entries are the SLPI core's path to its
  memory, and the SLPI cannot run without them.  Upstream Linux does the
  equivalent when it runs at EL2 without a hypervisor: the PAS remoteproc
  driver sets up the remote processor's own SMMU stream before
  auth_and_reset ("Peripheral Image Loader support for Qualcomm SoCs running
  Linux host at EL2", v4,
  https://lkml.iu.edu/hypermail/linux/kernel/2510.0/04426.html).

  What it does, at EL2 only (Op8El2Dxe.c EbsLast, right after UsbSid0.c's
  step: after QheeEl2SmmuHandoff dropped QHEE's entries and after the
  watchdog arming when there is one):
    1. Candidates come from QHEE's own table as QheeEl2SmmuPrepare recorded
       it before the first driver (SMR[0..NUMSMRG-1] at 0xC0001640, S2CR at
       0xC00018C0), not from numbers copied by hand: every valid entry whose
       whole match set (ID & ~MASK .. ID | MASK) lies in a selected stream
       range and whose S2CR is not TYPE fault.
    2. Ranges (switch bits):
         bit 0  SLPI  0x0540..0x057F
         bit 1  ADSP  0x1800..0x1BFF
       Sources (the phone's own device tree, Mu-Silicium
       Resources/DTBs/instantnoodle.dtb, decompiled in ):
         - ADSP: adsp_tbu@1519d000 "qcom,stream-id-range = <0x1800 0x400>",
           i.e. every stream of the ADSP's TBU.
         - SLPI: the SLPI's streams come in through anoc_2_tbu@15189000
           ("qcom,stream-id-range = <0x400 0x400>", shared with other
           masters).  The SLPI's FastRPC sessions are 0x541, 0x542, 0x543
           (msm_fastrpc compute_cb13..15, label "sdsprpc-smd"), QHEE's own
           SLPI entries above are 0x540/mask 0x20 (0x540, 0x560) and 0x56B,
           and no other stream in that device tree lies in 0x540..0x57F (the
           nearest are 0x520, tmc_etr, and 0x584, qcrypto).  So the
           64-stream block 0x540..0x57F that holds all of them is taken as
           the SLPI's; the device tree has no explicit "SSC range" property.
       ADSP (bit 1) is supported but off in the iteration-28 test
       (build-desktop.py --el2-dsp-streams=1).  With it on, QHEE's ADSP
       entries in the table are SMR 109 (0x180B, bank 75), 136..144 (0x1820..
       0x184A, bank 92) and 149 (0x1800, bank 93); 0x104B (bank 75), 0x65,
       0x45, 0x58A and 0x5A5 (bank 92) are outside the range and stay
       dropped.
    3. One context bank for all of them, chosen like UsbSid0.c does it but
       from 61 down to 57: GR1 CBAR reads 0x00020000 (EL2 "unused") and no
       valid S2CR names it.  62 is the first bank UsbSid0.c takes, 63 is
       Pcie0Hold.c's Wi-Fi bank; qcsmmu8250 takes its banks from the bottom
       ( EL2 capture: banks 2..56, SMRs 0..57).  The bank is set
       exactly like UsbSid0.c's (and UEFI's own bank 4): SCTLR 0x000000E0
       (M 0, so no translation: bypass; CFRE, CFIE, CFCFG: context faults
       reported), GR1 CBAR 0x0001F000 (S1 translate / S2 bypass); no TTBR,
       TCR or CBA2R writes.  So the SLPI reaches all of memory, as with no
       SMMU at all (QHEE's bank 86 was a translation context limited to what
       QHEE allowed; that limit is gone in this test).  If in the end no
       entry was written (all overlapped or no free slot), the bank's SCTLR
       and CBAR are put back as found.
    4. SMR slots: the highest invalid SMRs from NUMSMRG - 2 down to 128.
       NUMSMRG - 1 (149) is left for UsbSid0.c, which takes the highest
       invalid one before this runs; 128 and up is past what qcsmmu8250
       allocated at EL2 (0..57) and what op8slpi/op8adsp's route code
       accepts (<= 128 groups).
    5. sCR0.SMCFCFG is set (a stream that matches two SMRs is a conflict
       fault), so a candidate whose match set overlaps any valid SMR at this
       point ((IdA ^ IdB) & ~(MaskA | MaskB) == 0) is skipped, not written.
       The entries restored here are valid by then, so they count too.
    6. Per entry: S2CR = bank (TYPE translate), then SMR = QHEE's value
       (valid, ID, MASK) last, as UsbSid0.c orders it; each new slot is added
       to the EBS record's kept bitmap and count (0xC0001B98, 0xC0001B60), as
       UsbSid0.c does, so that record (and the copy in ACPI 'QHE2', written
       after this) still lists every SMR Windows starts with.

  This switch does not need QHEE_EL2_WDOG_BITE_MS (unlike UsbSid0.c): the
  restored streams must still be in place when Windows starts the SLPI, so
  the test boot runs on with no bite, and what it is for is read live from
  Windows (op8slpi's stage and log; the APPS SMMU registers through
  qcsmmu's mapping, kit/el2-capture.ps1: SMRs, S2CRs, CBAR and banks 57..63)
  plus the kept bitmap in ACPI 'QHE2'.  The record below is for a 900E read
  (事後讀取工具) when the switch is combined with --el2-wdog, and for any later
  DRAM read of this boot.  The SMMU writes are the same kind and place as
  UsbSid0.c's and QheeEl2SmmuHandoff's (which also runs with no watchdog).

  Record 'DSPS', 112 x u32 at DRAM 0xC0000B00..0xC0000CBF (OP8_REC_DSPS_*;
  free space after 'WIPE', inside the 900E TRACE.BIN window, not cleared by
  SEC), pre-filled 0xDEADDEAD, cleaned to DRAM:
    [0]  'DSPS' 0x53505344
    [1]  decision: 0 entered, no exit recorded; 1 no SMMUE0 table
         (QheeEl2SmmuPrepare did not run); 2 ID registers refused; 3 no
         candidate in the selected ranges; 4 no free bank in 61..57; 5 GR1 or
         bank page not mapped; 6 restored (at least one entry); 7 every
         candidate skipped (overlap or no free SMR slot)
    [2]  switch bits (QHEE_EL2_DSP_STREAMS)
    [3]  candidates found in the table   [4] restored
    [5]  skipped: overlap with a valid SMR   [6] skipped: no free SMR slot
    [7]  bank   [8] its SCTLR readback   [9] its GR1 CBAR readback
    [10] its FSR readback (bank +0x58)   [11] sCR0 at the end
    [12] NUMSMRG (sIDR0 [7:0])   [13] valid SMRs at the end
    [14] sGFSR at the end   [15] 0x600D0000 when done
    [16 + 6 * k], k = 0..15, one per candidate in table order:
         +0 QHEE's SMR index [7:0] | range bit [15:8] (1 SLPI, 2 ADSP) |
            status [31:24] (1 restored, 2 overlap, 3 no free slot, 4 written
            but the SMR does not read back valid, 5 not reached)
         +1 QHEE's SMR (table)   +2 QHEE's S2CR (table)
         +3 new SMR slot, or 0x80000000 | the overlapping SMR's index, or
            0xFFFFFFFF   +4 SMR readback   +5 S2CR readback
    Candidates past 16 are counted in [3] but not listed.  Words not written
    stay 0xDEADDEAD.

  2026-12-11 (開發記錄): bit 8 = fault-only bank
  (build-desktop.py --el2-dsp-streams=0x101).
  Iteration 28 (el2r7-dsp1, --el2-dsp-streams=1) bugchecked 0x50 inside
  qcsmmu8250's start routine about 20 s in, before op8slpi loaded.  QHEE's
  own S2CR for these two entries is 0x30000356: TYPE 0, translate through
  QHEE's bank 86 (whose GR1 CBAR reads 0x00000005 at EL2: stage 2 only,
  VMID 5), so the bypass bank of step 3 was not equivalent: a master that
  already emits one of these streams reaches all of memory through it.  Two
  explanations were left: (A) such a master wrote through the bypass into
  Windows' memory; (B) qcsmmu8250 mishandles the pre-existing entries (SMR
  147/148, the masked entry, two SMRs on one bank).  With bit 8 everything
  stays as in  (same candidates, same SMR slots, same bank
  choice 61..57, same S2CR / SMR writes and kept bitmap) except how the bank
  is set up in step 3: a stage-1 translating context with no valid
  translation, so every access of these streams takes a translation fault,
  is terminated and never reaches memory; the fault is recorded in the
  bank's FSR / FAR / FSYNR0 and GR1 CBFRSYNRA (stream ID), with no
  interrupt.  If (B), the boot bugchecks in qcsmmu8250's start again; if
  (A), it does not, and the bank shows a recorded fault.
  Register values (ARM SMMUv2 / MMU-500; offsets and fields as Linux
  drivers/iommu/arm/arm-smmu/arm-smmu.h names them; this SMMU's sIDR2 reads
  0x00005111 at EL2: IAS, OAS and UBS 36 bits, 4 KB and 64 KB granules;
  sCR0.VMID16EN is clear):
    SCTLR (CB +0x000)    0 first (M off while the bank is written), then
                         0x00000021 last: M (bit 0) translate; CFRE (bit 5)
                         a context fault returns an abort to the master
                         (SMMUv2 architecture as remembered, not checked
                         here: with 0 the terminated access would read as
                         zero / write ignored); CFIE (bit 6) 0: no context
                         fault interrupt, so qcsmmu8250 / Windows see none;
                         CFCFG (bit 7) 0: terminate, not stall (a stalled
                         master would wait for a RESUME nobody writes); TRE,
                         AFE, E, HUPCF, ASIDPNE 0.  The fault is recorded in
                         FSR / FAR / FSYNR0 / CBFRSYNRA whatever CFRE and CFIE
                         say.
    GR1 CBA2R (+0x800)   0x00000001: VA64 = the AArch64 TCR / TTBR format,
                         VMID16 0 (unused banks read 0 here at EL2).
    GR1 CBAR (+0x000)    0x0001F000, as in : TYPE 1 = stage 1
                         translate / stage 2 bypass, VMID 0, IRPTNDX 0 (CFIE
                         is 0 anyway); MemAttr / BPSHCFG only apply to the
                         stage-2 bypass, which no access gets to.
    ACTLR (CB +0x004)    0: unused banks hold random values at EL2
                         ( capture: bank 61 SCTLR 0x0E77671E,
                         FAR and FSYNR0 random too); the MMU-500
                         implementation controls (prefetch, CPRE) off.
    TCR2 (CB +0x010)     0x00038011: PASIZE 1 (36 bits = sIDR2.OAS), AS
                         (16-bit ASID), SEP 7 (upstream bus size), the
                         fields Linux arm_smmu_init_context_bank sets for an
                         AArch64 stage-1 bank.
    TTBR0, TTBR1 (CB +0x020, +0x028)  0, each as two 32-bit halves.
    TCR (CB +0x030)      0x809C009C: T0SZ 28 and T1SZ 28 (64 - 36, UBS 36
                         bits), EPD0 (bit 7) and EPD1 (bit 23) = no table
                         walk from either TTBR, TG0 4 KB (0), TG1 4 KB (2 at
                         [31:30]), cacheability / shareability 0.  Every
                         input address is then a translation fault (FSR.TF)
                         without any table read; an address outside both
                         ranges is a translation fault too.
    CONTEXTIDR, MAIR0, MAIR1 (CB +0x034, +0x038, +0x03C)  0.
    TLB: GR0 TLBIVMID (+0x064) = 0 (the CBAR VMID), then sTLBGSYNC (+0x070)
         and at most QHEE_DSPS_SYNC_POLLS reads of sTLBGSTATUS (+0x074) bit 0
         (GSACTIVE), as Linux invalidates a VMID; so no stale VMID 0 entry
         from earlier can translate for this bank.  The loop is bounded: a
         sync that does not end is recorded ([111] = 0), not waited for.
         The other VMID 0 banks (UEFI's 4, 6, 7; 62 UsbSid0.c, 63
         Pcie0Hold.c) bypass stage 1, so this costs them nothing.
    Then FSR (CB +0x058) is written 0xC00001FE (Linux ARM_SMMU_CB_FSR_FAULT,
    write 1 to clear), FAR (CB +0x060, two halves), FSYNR0 (CB +0x068),
    FSYNR1 (CB +0x06C) and GR1 CBFRSYNRA (+0x400) 0: from then on a set FSR
    bit is a fault since EBS, and FAR / FSYNR0 / CBFRSYNRA are that fault's
    (the first one; FSR.MULTI, bit 31, marks more).  FSR.TF is bit 1;
    FSYNR0: PLVL [1:0], WNR bit 4, S1CBNDX [23:16]; CBFRSYNRA [15:0]: the
    stream ID.
  The S2CRs and SMRs are written after this, as in  (S2CR =
  bank, SMR last), so nothing reaches the bank before it is complete.  If in
  the end nothing is routed to the bank, SCTLR and CBAR are put back as
  found (CBA2R and the rest stay: the bank is unused then).
  Record with bit 8: at most 14 candidates are listed ([3] still counts
  all); words 100..111 (where entries 14 and 15 would be) hold the setup:
    [100] 'FLTB' 0x42544C46   [101] SCTLR readback   [102] TCR readback
    [103] TCR2 readback   [104] GR1 CBA2R readback   [105] TTBR0 low readback
    [106] FSR as found (before the clear)   [107] FSR after the clear
    [108] FAR low after the clear   [109] FSYNR0 after the clear
    [110] GR1 CBFRSYNRA after the clear
    [111] TLB sync: polls left (0 = GSACTIVE still set after
          QHEE_DSPS_SYNC_POLLS reads)
  Bit 8 without bit 0 or bit 1 is refused at build time.  The bypass mode
  (bit 8 clear) is left as it was, but  showed it destructive
  (開發記錄): not to be used.

  2026-12-11 (開發記錄): SMR slots at most 126 (step 4
  changes; the rest, bit 8 included, is as in ).  The 0x50 of
  iterations 28 and 29 is qcsmmu8250's own limit, found in 
  (static read of the deployed qcsmmu8250.sys a66fb0b2, notes in
  el2gaps/iter30/notes.md): its start routine
  (SmmuInitHardware, RVA 0x22280) imports the SMRs firmware left valid into
  a stack buffer with 128 slots, but the import loop (PopulateXBLEntries,
  RVA 0x21538) runs over all NUMSMRG SMRs (150 at EL2; under QHEE at EL1 it
  sees at most 128, so it never got there) and marks the slot of every
  valid SMR i with no bound: a valid SMR at index 128 or above writes into
  the caller's stack frame.  Index 147 (our masked SLPI entry in iterations
  28/29) is the high half of the start routine's registry-key handle,
  which gives exactly the 0x50 seen; 148/149 hit unused locals (so
  UsbSid0.c's SMR 149 survived by luck).  The same loop takes the bank as
  S2CR & 0xFF and writes per-bank state with no bound against 64 (bank 75
  was the earlier el2b 0x7E).  Masks, several SMRs on one bank and the
  number of entries are no problem there; imported entries are kept as they
  are and qcsmmu8250's allocator skips their slots.
  So now:
    - the slots are the highest invalid SMRs from min(NUMSMRG, 128) - 2
      down to QHEE_DSPS_SLOT_FLOOR (64): 126 and 125 for the two SLPI
      entries when they are free.  127 is kept free for UsbSid0.c's SID 0
      entry, which is to move there from NUMSMRG - 1 (149) in a later round
      (UsbSid0.c is not changed here).  64 keeps clear of what qcsmmu8250
      allocates from the bottom at EL2 (0..57,  capture); the
      BDS Wi-Fi entry (SMR 102, bank 63, out-of-tree Pcie0Hold.c) is valid
      and so skipped.
    - before anything is written (bank set-up included), the entries that
      need a slot (candidates that overlap no valid SMR) are counted
      against the free slots in that range; if they do not all fit, or the
      top slot would be 128 or above, or the chosen bank 64 or above
      (neither can happen with these constants; checked anyway), nothing
      is written and the record says decision 8 ([1] = 8; [4] 0, [5]
      candidates overlapping a valid SMR, [6] entries left without a slot).
  The op8slpi route code's "at most 128 groups" matches this limit.

  2026-12-11 (開發記錄): first use of bit 1 alone
  (build-desktop.py --el2-dsp-streams=2, RAM image el2r10-adsp), i.e. QHEE's
  ADSP entries (its SMR 109, 136..144 and 149: 11 entries, SIDs 0x1800 ..
  0x184D) on the bypass bank of step 3 (bit 8 clear).  The "not to be used"
  for the bypass mode above was written about the SLPI entries of
  ;  then traced that 0x50 to qcsmmu8250's SMR-index
  limit, not to the bypass.  The ADSP stays in reset until op8adsp's EL2
  start () releases it, so no master emits these streams before
  then, and QHEE's ADSP contexts (banks 75, 92, 93) are stage-2 identity
  maps for the DSP's physical addresses (iterations 33/34), which bypass
  matches for the addresses the DSP uses.  Host test (iter36/hosttest,
  harness of , QHE2 of 啟動工具 #2175, bits 2): slots 126 down to
  116, bank 61, SCTLR 0x000000E0, GR1 CBAR 0x0001F000, kept 3 -> 14; no
  candidate overlaps a valid SMR at EBS, and none can overlap the ADSP-range
  SMRs qcsmmu8250 adds later ( capture: 0x1B21 .. 0x1B58; bits
  8 and 9 differ and no mask here covers them).  Bank 61's FSR read 0 at
  EL2 ( capture), so CFIE in SCTLR 0xE0 raises nothing.  No
  code change in this iteration.

  2026-12-11 (開發記錄; "Plan approved by the owner", step
  1: SMMU routes at EL2 are built by our firmware only, from generated data;
  our drivers at EL2 only check that a route exists): renamed from
  DspStreams.c to StreamRoutes.c (QheeEl2DspStreams -> QheeEl2StreamRoutes),
  the one module that builds the EL2 stream routes Windows' DSP drivers
  need.  UsbSid0.c (SID 0, SMR NUMSMRG - 1) and Pcie0Hold.c (Wi-Fi, bank
  63) stay as they are for now; they move here in a later iteration.
  Iteration 36 showed what was still missing: the ADSP ran at EL2 (its own
  streams restored by bit 1), but op8adsp's audio path could not start
  (RingErr 2): the ADSP reads Windows' audio buffers through stream 0x1801,
  a stream QHEE never had an entry for (under QHEE, Linux / op8adsp
  stream.inc program it themselves), and stream.inc's own write path refuses
  an SMMU with more than 128 groups (NUMSMRG 150 at EL2).
  Two sources of entries now, each selected by switch bits:
    bits 0, 1  the DSPs' own streams: QHEE's recorded table, as before
               (steps 1..6 above, unchanged);
    bits 2, 3  OS-side streams, i.e. what a DSP reads or writes for a
               Windows driver: Op8DtStreams.h, generated by
               Op8Pkg/Tools/op8streams.py from the phone's vendor device
               tree (the `iommus` of the nodes Linux uses for them; no SID
               typed by hand; source file, its SHA-256 and the node paths are
               in that header):
                 bit 2  ADSP, owner op8adsp: SID 0x1801 mask 0, audio DMA
                        (/soc/qcom,msm-audio-apr/qcom,msm-audio-ion;
                        its qcom,smmu-sid-mask 0xF is the SID bits carried in
                        address bits 32+, not an SMR mask)
                 bit 3  SLPI, owner op8slpi: SIDs 0x541..0x543 mask 0, SDSP
                        FastRPC compute_cb13..15 (for the next iteration;
                        off in el2r11-audio)
  Candidates are QHEE's (in table order) then the DT entries (in table
  order), so with bit 1 the ADSP's own entries take the same slots as in
   (126 down to 116) and the audio entry the next one (115).
  All of them go to the one bank of step 3 (bypass, or fault-only with bit
  8), slots from Top (126) down to QHEE_DSPS_SLOT_FLOOR (64), bank < 64.
  What changed in the checks (they run before anything is written):
    - any candidate whose match set overlaps a valid SMR, or another
      candidate's, refuses the whole step: decision 9, nothing written
      (before, an overlapping candidate was skipped and the rest written;
      sCR0.SMCFCFG is set, so two matching SMRs would be a conflict fault
      for that stream).  The per-entry overlap test at write time stays as a
      second guard.
    - slots: as  (decision 8 when the candidates do not all fit
      in Top..64 or the bank would be 64 or above).
  Record 'DSPS' grows from 0x1C0 to 0x200 bytes (128 words; Op8Records.h):
    entry word +0: bits [23:16] = 0x80 | DT table index for a DT entry (0
       for a QHEE entry), [7:0] = 0xFF for a DT entry (QHEE's SMR index
       otherwise), [15:8] the switch bit (1, 2, 4, 8); +2: the DT entry's
       owner tag ('ADSP' / 'SLPI') instead of QHEE's S2CR; status 2
       (overlap) +3: 0x80000000 | the valid SMR's index, or 0x40000000 | the
       earlier candidate's number (candidate-candidate overlap).
    [1] decision 9: refused, a candidate overlaps a valid SMR or another
        candidate (nothing written; [5] = how many overlaps).
    [112] 'DTS1' 0x31535444  [113] OP8_DT_STREAMS_SOURCE_SHA32 (first 4
    bytes of the DT source's SHA-256)  [114] OP8_DT_STREAMS_COUNT
    [115] DT candidates the switch bits selected  [116] QHEE-table
    candidates  [117] overlaps with a valid SMR  [118] overlaps between
    candidates  [119] free slots in Top..64  [120] Top  [121] slots needed
    [122..127] unwritten (0xDEADDEAD).
  The 16-entry list holds both kinds (bits 1 + 2: 12 entries); with bit 8
  still 14 (words 100..111 are the bank setup).

  QHEE_EL2_DSP_STREAMS stays 0 here (Op8El2Config.h); build-desktop.py
  --el2-dsp-streams=N (RAM variants only) gives it to the staged Op8El2Dxe
  compile (build-op8el2.sh -D).  With 0 this file compiles to nothing and
  Op8El2Dxe.c makes no call, so the Mu build's Op8El2Dxe is unchanged.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

 #if QHEE_EL2_DSP_STREAMS

  // bit 8 (fault-only bank) added; the check below was "& ~3" with the same message
  // bits 2 and 3 (DT-generated OS-side streams) added; the two checks were "& ~0x103" (message
  // "takes bit 0 (SLPI) and bit 1 (ADSP) only (and bit 8, fault-only bank)") and "!(... & 3)"
  // (message "bit 8 (fault-only bank) needs bit 0 (SLPI) or bit 1 (ADSP)")
  #if (QHEE_EL2_DSP_STREAMS & ~0x10F)
   #error QHEE_EL2_DSP_STREAMS takes bit 0 (SLPI), bit 1 (ADSP), bit 2 (DT: ADSP audio DMA), bit 3 (DT: SDSP FastRPC) and bit 8 (fault-only bank)
  #endif
  #if (QHEE_EL2_DSP_STREAMS & 0x100) && !(QHEE_EL2_DSP_STREAMS & 0xF)
   #error QHEE_EL2_DSP_STREAMS bit 8 (fault-only bank) needs one of bits 0..3
  #endif

//
// Iteration 37: the OS-side streams, generated from the phone's device tree
// by Tools/op8streams.py (file header, "").
//
#include "Op8DtStreams.h"

#define QHEE_DSPS_DT_BITS      0x0CU                          // switch bits of Op8DtStreams.h entries
#define QHEE_DSPS_DT_REC       112U                           // first record word of the 'DTS1' part
#define QHEE_DSPS_DT_TAG       0x31535444U                    // 'DTS1'
#define QHEE_DSPS_DT_INDEX     0x80U                          // entry word +0 [23:16]: 0x80 | DT table index
#define QHEE_DSPS_OVL_CAND     0x40000000U                    // entry word +3: overlap with an earlier candidate

STATIC_ASSERT (OP8_DT_STREAMS_COUNT < QHEE_DSPS_DT_INDEX, "DT table index fits [22:16]");

#define QHEE_DSPS_REC          OP8_REC_DSPS_BASE
#define QHEE_DSPS_WORDS        (OP8_REC_DSPS_SIZE / 4U)       // 112 (was 128)
#define QHEE_DSPS_ENTRIES      16U                            // entries listed in the record
#define QHEE_DSPS_ENTRY_WORDS  6U
#define QHEE_DSPS_BANK_TOP     61U                            // 62: UsbSid0.c, 63: Pcie0Hold.c
#define QHEE_DSPS_BANK_LOW     57U
#define QHEE_DSPS_SLOT_LOW     128U                           // past qcsmmu8250's SMRs and the 128-group route code
                                                              // (no longer used; QHEE_DSPS_SLOT_FLOOR below)

//
// Iteration 31: qcsmmu8250's import limit (file header, "";
// el2gaps/iter30/notes.md): a firmware-left valid SMR must have
// an index below 128 and name a bank below 64, else its start routine
// writes past a 128-slot stack buffer (0x50 of iterations 28/29) or past
// its 64-bank table.
//
#define QHEE_DSPS_QCSMMU_SMRS  128U                           // valid SMR index < 128 (qcsmmu8250 PopulateXBLEntries)
#define QHEE_DSPS_QCSMMU_CBS   64U                            // S2CR CBNDX < 64 (same routine)
#define QHEE_DSPS_SLOT_KEEP    1U                             // slots kept free at the top: 127 for UsbSid0.c's SID 0 (later round)
#define QHEE_DSPS_SLOT_FLOOR   64U                            // lowest slot taken; qcsmmu8250 allocates 0..57 at EL2

STATIC_ASSERT (QHEE_DSPS_BANK_TOP < QHEE_DSPS_QCSMMU_CBS, "DSPS bank below qcsmmu8250's 64");
STATIC_ASSERT (QHEE_DSPS_SLOT_FLOOR + 1U + QHEE_DSPS_SLOT_KEEP < QHEE_DSPS_QCSMMU_SMRS, "DSPS slot range below qcsmmu8250's 128");

// + the 16-word 'DTS1' part; was
// "STATIC_ASSERT (OP8_REC_DSPS_SIZE == 4U * (16U + QHEE_DSPS_ENTRIES * QHEE_DSPS_ENTRY_WORDS), "DSPS record size");"
STATIC_ASSERT (16U + QHEE_DSPS_ENTRIES * QHEE_DSPS_ENTRY_WORDS == QHEE_DSPS_DT_REC, "DSPS entries end where 'DTS1' starts");
STATIC_ASSERT (OP8_REC_DSPS_SIZE == 4U * (QHEE_DSPS_DT_REC + 16U), "DSPS record size");

//
// Iteration 29: bit 8 = the bank is a translating, fault-only context (file
// header, "bit 8 = fault-only bank").  Then entries 14 and 15 of the record
// hold the bank setup (words 100..111), so 14 candidates are listed.
//
#define QHEE_DSPS_FAULT_BANK   0x100U
 #if (QHEE_EL2_DSP_STREAMS & QHEE_DSPS_FAULT_BANK)
#define QHEE_DSPS_LISTED       14U
#define QHEE_DSPS_FLT_REC      100U                           // first record word of the setup readbacks
#define QHEE_DSPS_FLT_SCTLR    0x00000021U                    // M | CFRE; CFIE 0, CFCFG 0 (terminate)
#define QHEE_DSPS_FLT_TCR      0x809C009CU                    // T0SZ/T1SZ 28, EPD0, EPD1, TG0 4 KB, TG1 4 KB
#define QHEE_DSPS_FLT_TCR2     0x00038011U                    // PASIZE 1 (36 bits), AS, SEP 7
#define QHEE_DSPS_FLT_CBA2R    0x00000001U                    // VA64
#define QHEE_DSPS_FSR_FAULT    0xC00001FEU                    // Linux ARM_SMMU_CB_FSR_FAULT (write 1 to clear)
#define QHEE_DSPS_SYNC_POLLS   1000000U                       // sTLBGSTATUS reads before giving up (Linux: 1 s)
// the setup words end where 'DTS1' starts; was "4U * (QHEE_DSPS_FLT_REC + 12U) == OP8_REC_DSPS_SIZE"
STATIC_ASSERT (QHEE_DSPS_FLT_REC + 12U == QHEE_DSPS_DT_REC, "DSPS fault-bank words");
STATIC_ASSERT (16U + QHEE_DSPS_LISTED * QHEE_DSPS_ENTRY_WORDS == QHEE_DSPS_FLT_REC, "DSPS listed entries end where the setup words start");
 #else
#define QHEE_DSPS_LISTED       QHEE_DSPS_ENTRIES
 #endif

//
// The stream ranges, one per switch bit (sources in the file header).
//
typedef struct {
  UINT32    Bit;
  UINT32    Lo;
  UINT32    Hi;
} QHEE_DSP_RANGE;

STATIC CONST QHEE_DSP_RANGE  mQheeDspRanges[] = {
  { BIT0, 0x0540U, 0x057FU },              // SLPI (SSC): anoc_2_tbu streams of the SLPI, see header
  { BIT1, 0x1800U, 0x1BFFU },              // ADSP (LPASS): adsp_tbu qcom,stream-id-range <0x1800 0x400>
};

//
// Which selected range holds every stream the SMR matches (bit of the range),
// or 0.  An SMR matches ID with any of the MASK bits changed, so its match set
// runs from ID & ~MASK to ID | MASK.
//
STATIC
UINT32
QheeDspRangeOf (
  IN UINT32  Smr
  )
{
  UINT32  Id;
  UINT32  Mask;
  UINT32  Index;

  Id   = Smr & 0x7FFFU;
  Mask = (Smr >> 16) & 0x7FFFU;
  for (Index = 0; Index < ARRAY_SIZE (mQheeDspRanges); Index++) {
    if (((QHEE_EL2_DSP_STREAMS & mQheeDspRanges[Index].Bit) != 0) &&
        ((Id & ~Mask) >= mQheeDspRanges[Index].Lo) &&
        ((Id | Mask) <= mQheeDspRanges[Index].Hi))
    {
      return mQheeDspRanges[Index].Bit;
    }
  }

  return 0;
}

//
// Iteration 37: TRUE when two SMR values match a common stream (their IDs
// agree on every bit neither of them masks; QheeDspOverlap's test).
//
STATIC
BOOLEAN
QheeSmrCommon (
  IN UINT32  A,
  IN UINT32  B
  )
{
  return (BOOLEAN)((((A ^ B) & 0x7FFFU) & ~(((A >> 16) | (B >> 16)) & 0x7FFFU)) == 0);
}

//
// Iteration 37: candidate number Pos of this step, from both sources (file
// header, "").  Pos < TabNum: QHEE's table entry Pos, a candidate
// when it is valid, not TYPE fault and in a range of a selected bit (bits 0,
// 1; step 1's test, unchanged).  Pos >= TabNum: entry Pos - TabNum of the
// generated Op8DtStreams.h, a candidate when its bit (2 or 3) is selected.
// Gives the SMR to write (valid | MASK << 16 | ID), Info (QHEE's S2CR, or the
// DT entry's owner tag) and the record entry's word +0 without the status
// (QHEE's SMR index [7:0], or 0xFF and 0x80 | the DT index in [23:16]; the
// switch bit in [15:8]).  FALSE when Pos is not a candidate.
//
STATIC
BOOLEAN
QheeRouteCand (
  IN  volatile UINT32  *Tab,
  IN  UINT32           TabNum,
  IN  UINT32           Pos,
  OUT UINT32           *Smr,
  OUT UINT32           *Info,
  OUT UINT32           *Word0
  )
{
  CONST OP8_DT_STREAM  *Dt;
  UINT32               Bit;

  if (Pos < TabNum) {
    *Smr  = Tab[Pos];
    *Info = Tab[QHEE_SMMU_MAX_SMR + Pos];
    Bit   = QheeDspRangeOf (*Smr);
    if (((*Smr & 0x80000000U) == 0) || (((*Info >> 16) & 3) == 2) || (Bit == 0)) {
      return FALSE;                         // not valid, TYPE fault, or not in a selected range (step 1)
    }

    *Word0 = (Bit << 8) | Pos;
    return TRUE;
  }

  Pos -= TabNum;
  if (Pos >= OP8_DT_STREAMS_COUNT) {
    return FALSE;
  }

  Dt = &mOp8DtStreams[Pos];
  if ((Dt->Bit & QHEE_DSPS_DT_BITS & QHEE_EL2_DSP_STREAMS) == 0) {
    return FALSE;                           // its bit is not selected
  }

  *Smr   = 0x80000000U | ((UINT32)(Dt->Mask & 0x7FFFU) << 16) | (UINT32)(Dt->Sid & 0x7FFFU);
  *Info  = Dt->Owner;
  *Word0 = ((QHEE_DSPS_DT_INDEX | Pos) << 16) | (Dt->Bit << 8) | 0xFFU;
  return TRUE;
}

//
// Index of a valid SMR (< Num) whose match set overlaps that of Smr, or
// 0xFFFFFFFF.  Two SMRs match a common stream when their IDs agree on every
// bit neither of them masks.
//
STATIC
UINT32
QheeDspOverlap (
  IN volatile UINT32  *Gr0,
  IN UINT32           Num,
  IN UINT32           Smr
  )
{
  UINT32  Index;
  UINT32  Other;

  for (Index = 0; Index < Num; Index++) {
    Other = Gr0[(0x800 / 4) + Index];
    if ((Other & 0x80000000U) == 0) {
      continue;
    }

    if ((((Smr ^ Other) & 0x7FFFU) & ~(((Smr >> 16) | (Other >> 16)) & 0x7FFFU)) == 0) {
      return Index;
    }
  }

  return 0xFFFFFFFFU;
}

STATIC
VOID
QheeDspsFinish (
  IN volatile UINT32  *Gr0,
  IN UINT32           Num,
  IN UINT32           Decision
  )
{
  volatile UINT32  *Out;
  UINT32           Index;
  UINT32           Valid;

  Out   = (volatile UINT32 *)(UINTN)QHEE_DSPS_REC;
  Valid = 0;
  for (Index = 0; Index < Num; Index++) {
    if ((Gr0[(0x800 / 4) + Index] & 0x80000000U) != 0) {
      Valid++;
    }
  }

  Out[1]  = Decision;
  Out[11] = Gr0[0x00 / 4];                  // sCR0
  Out[13] = Valid;
  Out[14] = Gr0[0x48 / 4];                  // sGFSR
  Out[15] = OP8_REC_DONE;
  QheeSmmuClean (QHEE_DSPS_REC, QHEE_DSPS_REC + 4 * QHEE_DSPS_WORDS);
}

 #if (QHEE_EL2_DSP_STREAMS & QHEE_DSPS_FAULT_BANK)

//
// Iteration 29: set the chosen bank up as a stage-1 translating context with
// no valid translation (every access a terminated translation fault,
// recorded, no interrupt).  Values and reasons in the file header ("bit 8 =
// fault-only bank").  Gr1 / Cb pages are mapped by the caller; no SMR names
// the bank yet.  Returns the TLB sync polls left (0: sync did not finish).
//
STATIC
UINT32
QheeDspsFaultBank (
  IN volatile UINT32  *Gr0,
  IN UINT64           Page,
  IN UINT64           Cb,
  IN UINT32           Bank,
  IN volatile UINT32  *Out
  )
{
  volatile UINT32  *Gr1;
  volatile UINT32  *Reg;
  UINT32           Polls;

  Gr1 = Gr0 + (Page / 4);
  Reg = (volatile UINT32 *)(UINTN)Cb;

  Reg[0x000 / 4] = 0;                                   // SCTLR: M 0 while the bank is written
  __asm__ volatile ("dsb sy" ::: "memory");
  Gr1[(0x800 / 4) + Bank] = QHEE_DSPS_FLT_CBA2R;       // GR1 CBA2R: VA64 (AArch64 TCR / TTBR format), VMID16 0
  Gr1[Bank]               = 0x0001F000U;               // GR1 CBAR: S1 translate / S2 bypass, VMID 0 (as )
  Reg[0x004 / 4]          = 0;                         // ACTLR: implementation controls off (random at EL2)
  Reg[0x010 / 4]          = QHEE_DSPS_FLT_TCR2;        // TCR2: PASIZE 36 bits, AS, SEP upstream
  Reg[0x020 / 4]          = 0;                         // TTBR0 low
  Reg[0x024 / 4]          = 0;                         // TTBR0 high (ASID 0)
  Reg[0x028 / 4]          = 0;                         // TTBR1 low
  Reg[0x02C / 4]          = 0;                         // TTBR1 high
  Reg[0x030 / 4]          = QHEE_DSPS_FLT_TCR;         // TCR: EPD0 | EPD1, no table walk at all
  Reg[0x034 / 4]          = 0;                         // CONTEXTIDR
  Reg[0x038 / 4]          = 0;                         // MAIR0
  Reg[0x03C / 4]          = 0;                         // MAIR1
  __asm__ volatile ("dsb sy" ::: "memory");

  Gr0[0x64 / 4] = 0;                                   // TLBIVMID: VMID 0 (the CBAR VMID)
  __asm__ volatile ("dsb sy" ::: "memory");
  Gr0[0x70 / 4] = 0;                                   // sTLBGSYNC
  __asm__ volatile ("dsb sy" ::: "memory");
  for (Polls = QHEE_DSPS_SYNC_POLLS; Polls > 0; Polls--) {
    if ((QheeRead32 (QHEE_SMMU_GR0 + 0x74) & BIT0) == 0) {   // sTLBGSTATUS.GSACTIVE clear: done
      break;
    }
  }

  Reg[0x000 / 4] = QHEE_DSPS_FLT_SCTLR;                // SCTLR last: M | CFRE (CFIE 0, CFCFG 0 = terminate)
  __asm__ volatile ("dsb sy\n isb" ::: "memory");

  Out[QHEE_DSPS_FLT_REC + 6] = QheeRead32 (Cb + 0x058);   // FSR as found
  Reg[0x058 / 4]             = QHEE_DSPS_FSR_FAULT;       // FSR: write 1 to clear every fault bit
  Reg[0x060 / 4]             = 0;                         // FAR low
  Reg[0x064 / 4]             = 0;                         // FAR high
  Reg[0x068 / 4]             = 0;                         // FSYNR0
  Reg[0x06C / 4]             = 0;                         // FSYNR1
  Gr1[(0x400 / 4) + Bank]    = 0;                         // GR1 CBFRSYNRA (stream ID of the last fault)
  __asm__ volatile ("dsb sy\n isb" ::: "memory");

  Out[QHEE_DSPS_FLT_REC + 0]  = 0x42544C46U;              // 'FLTB'
  Out[QHEE_DSPS_FLT_REC + 1]  = QheeRead32 (Cb + 0x000);  // SCTLR
  Out[QHEE_DSPS_FLT_REC + 2]  = QheeRead32 (Cb + 0x030);  // TCR
  Out[QHEE_DSPS_FLT_REC + 3]  = QheeRead32 (Cb + 0x010);  // TCR2
  Out[QHEE_DSPS_FLT_REC + 4]  = Gr1[(0x800 / 4) + Bank];  // CBA2R
  Out[QHEE_DSPS_FLT_REC + 5]  = QheeRead32 (Cb + 0x020);  // TTBR0 low
  Out[QHEE_DSPS_FLT_REC + 7]  = QheeRead32 (Cb + 0x058);  // FSR after the clear
  Out[QHEE_DSPS_FLT_REC + 8]  = QheeRead32 (Cb + 0x060);  // FAR low after the clear
  Out[QHEE_DSPS_FLT_REC + 9]  = QheeRead32 (Cb + 0x068);  // FSYNR0 after the clear
  Out[QHEE_DSPS_FLT_REC + 10] = Gr1[(0x400 / 4) + Bank];  // CBFRSYNRA after the clear
  Out[QHEE_DSPS_FLT_REC + 11] = Polls;                    // TLB sync polls left
  QheeSmmuClean (QHEE_DSPS_REC, QHEE_DSPS_REC + 4 * QHEE_DSPS_WORDS);
  return Polls;
}

 #endif

//
// Iteration 37: was QheeEl2DspStreams (DspStreams.c); same call site
// (Op8El2Dxe.c EbsLast, right after UsbSid0.c's step).
//
VOID
QheeEl2StreamRoutes (
  VOID
  )
{
  volatile UINT32  *Gr0;
  volatile UINT32  *Out;
  volatile UINT32  *Ent;
  volatile UINT64  *Rec;
  volatile UINT64  *Hdr;
  volatile UINT32  *Tab;
  UINT32           Idr0;
  UINT32           Idr1;
  UINT32           Num;
  UINT32           TabNum;
  UINT32           Banks;
  UINT32           Index;
  UINT32           Other;
  UINT32           Smr;
  UINT32           S2cr;
  UINT32           Slot;
  UINT32           Bank;
  UINT32           Attr;
  UINT32           MapGr1;
  UINT32           MapCb;
  UINT32           Found;
  UINT32           Listed;
  UINT32           Restored;
  UINT32           Overlap;
  UINT32           NoSlot;
  UINT32           OldSctlr;
  UINT32           Top;                     // highest slot taken (min(Num, 128) - 2)
  UINT32           Need;                    // entries that need a slot
  UINT32           Free;                    // free slots in Top..QHEE_DSPS_SLOT_FLOOR
  UINT32           Word0;                   // record entry word +0 from QheeRouteCand
  UINT32           Earlier;                 // candidate-candidate overlap test
  UINT32           EarlierNo;
  UINT32           EarlierSmr;
  UINT32           EarlierInfo;
  UINT32           EarlierWord0;
  UINT32           Pairs;                   // candidates overlapping an earlier candidate
  UINT32           TabFound;                // candidates from QHEE's table
  UINT32           DtFound;                 // candidates from Op8DtStreams.h
  UINT32           Total;                   // TabNum + OP8_DT_STREAMS_COUNT
  UINT64           Page;
  UINT64           Cb0;
  BOOLEAN          Routed;

  if (!Op8IsEl2 ()) {                       // Op8El2Dxe.c calls this from EbsLast at EL2 only; checked again
    return;
  }

  Gr0 = (volatile UINT32 *)(UINTN)QHEE_SMMU_GR0;
  Out = (volatile UINT32 *)(UINTN)QHEE_DSPS_REC;
  Rec = (volatile UINT64 *)(UINTN)OP8_REC_SMMUE0_BASE;
  Tab = (volatile UINT32 *)(UINTN)OP8_REC_SMMUE0_SMR;
  Hdr = (volatile UINT64 *)(UINTN)OP8_REC_SMMUEBS_BASE;
  for (Index = 0; Index < QHEE_DSPS_WORDS; Index++) {
    Out[Index] = OP8_REC_UNWRITTEN;
  }

  Out[0] = OP8_REC_DSPS_TAG;                // 'DSPS'
  Out[1] = 0;                               // entered, no exit recorded
  Out[2] = QHEE_EL2_DSP_STREAMS;
  Out[QHEE_DSPS_DT_REC + 0] = QHEE_DSPS_DT_TAG;               // 'DTS1'
  Out[QHEE_DSPS_DT_REC + 1] = OP8_DT_STREAMS_SOURCE_SHA32;    // which device tree the table came from
  Out[QHEE_DSPS_DT_REC + 2] = OP8_DT_STREAMS_COUNT;
  QheeSmmuClean (QHEE_DSPS_REC, QHEE_DSPS_REC + 4 * QHEE_DSPS_WORDS);

  Idr0  = Gr0[0x20 / 4];
  Idr1  = Gr0[0x24 / 4];
  Num   = Idr0 & 0xFF;
  Banks = Idr1 & 0xFF;
  if (Num > QHEE_SMMU_MAX_SMR) {
    Num = QHEE_SMMU_MAX_SMR;
  }

  Out[12] = Idr0 & 0xFF;

  // QHEE's table must be there (QheeEl2SmmuPrepare ran at EL2 before the first driver)
  // only when bit 0 or 1 asks for its entries; with DT bits alone it is not read (TabNum 0)
  TabNum = 0;
  if ((QHEE_EL2_DSP_STREAMS & 3) != 0) {
    if (Rec[0] != OP8_REC_SMMUE0_MAGIC64) {
      QheeDspsFinish (Gr0, Num, 1);
      return;
    }

    TabNum = (UINT32)Rec[4];                // NUMSMRG as QheeEl2SmmuPrepare clamped it
    if (TabNum > QHEE_SMMU_MAX_SMR) {
      TabNum = QHEE_SMMU_MAX_SMR;
    }
  }

  Total = TabNum + OP8_DT_STREAMS_COUNT;    // candidate positions (QheeRouteCand)

  // stream matching (sIDR0.SMS), 15-bit SMRs (sCR0.EXIDENABLE clear), groups and banks present (as UsbSid0.c)
  if ((Idr0 == 0xFFFFFFFFU) || ((Idr0 & BIT27) == 0) || ((Gr0[0x00 / 4] & BIT3) != 0) || (Num == 0) ||
      (Banks <= QHEE_DSPS_BANK_TOP))
  {
    QheeDspsFinish (Gr0, Num, 2);
    return;
  }

  //
  // 1. Candidates from QHEE's table.
  //    Iteration 37: then the selected entries of Op8DtStreams.h
  //    (QheeRouteCand; the loop ran over QHEE's table only: "Index < TabNum",
  //    with the test now in QheeRouteCand).
  //
  Found    = 0;
  TabFound = 0;
  DtFound  = 0;
  for (Index = 0; Index < Total; Index++) {
    if (!QheeRouteCand (Tab, TabNum, Index, &Smr, &S2cr, &Word0)) {
      continue;                             // not valid, TYPE fault, or not in a selected range (DT: bit not selected)
    }

    if (Found < QHEE_DSPS_LISTED) {         // was QHEE_DSPS_ENTRIES (14 with bit 8)
      Ent    = Out + 16 + QHEE_DSPS_ENTRY_WORDS * Found;
      Ent[0] = (5U << 24) | Word0;          // status 5: not reached yet (Word0 from QheeRouteCand;
                                            // was "(QheeDspRangeOf (Smr) << 8) | Index")
      Ent[1] = Smr;
      Ent[2] = S2cr;                        // the owner tag for a DT entry
    }

    if (Index < TabNum) {
      TabFound++;
    } else {
      DtFound++;
    }

    Found++;
  }

  Out[3]                    = Found;
  Out[QHEE_DSPS_DT_REC + 3] = DtFound;      // 
  Out[QHEE_DSPS_DT_REC + 4] = TabFound;
  QheeSmmuClean (QHEE_DSPS_REC, QHEE_DSPS_REC + 4 * QHEE_DSPS_WORDS);
  if (Found == 0) {
    QheeDspsFinish (Gr0, Num, 3);
    return;
  }

  //
  // Iteration 31: qcsmmu8250's limit (file header).  Slots only from Top =
  // min(Num, 128) - 2 down to QHEE_DSPS_SLOT_FLOOR; the entries that will
  // need one (candidates overlapping no valid SMR) must all fit there, else
  // nothing at all is written (decision 8).
  //
  Top  = 0;
  Free = 0;
  if (Num > QHEE_DSPS_SLOT_FLOOR + QHEE_DSPS_SLOT_KEEP) {
    Top = ((Num < QHEE_DSPS_QCSMMU_SMRS) ? Num : QHEE_DSPS_QCSMMU_SMRS) - 1U - QHEE_DSPS_SLOT_KEEP;   // 126 at EL2 (NUMSMRG 150)
    for (Other = QHEE_DSPS_SLOT_FLOOR; Other <= Top; Other++) {
      if ((Gr0[(0x800 / 4) + Other] & 0x80000000U) == 0) {
        Free++;
      }
    }
  }

  //
  // Iteration 37: the same pass also checks every candidate against the
  // valid SMRs and against the candidates before it (file header, "iteration
  // 37"); any overlap refuses the whole step (decision 9, nothing written).
  // The loop ran over QHEE's table only ("Index < TabNum", with step 1's test
  // written out here, comment "same candidate test as step 1").
  //
  Need    = 0;
  Overlap = 0;
  Pairs   = 0;
  Listed  = 0;
  for (Index = 0; Index < Total; Index++) {
    if (!QheeRouteCand (Tab, TabNum, Index, &Smr, &S2cr, &Word0)) {
      continue;                             // same candidate test as step 1
    }

    Ent = (Listed < QHEE_DSPS_LISTED) ? (Out + 16 + QHEE_DSPS_ENTRY_WORDS * Listed) : NULL;
    Listed++;

    Other = QheeDspOverlap (Gr0, Num, Smr);
    if (Other != 0xFFFFFFFFU) {
      Overlap++;
      if (Ent != NULL) {
        Ent[0] = (Ent[0] & 0x00FFFFFFU) | (2U << 24);
        Ent[3] = 0x80000000U | Other;
      }

      continue;
    }

    EarlierNo = 0;
    for (Earlier = 0; Earlier < Index; Earlier++) {
      if (!QheeRouteCand (Tab, TabNum, Earlier, &EarlierSmr, &EarlierInfo, &EarlierWord0)) {
        continue;
      }

      if (QheeSmrCommon (Smr, EarlierSmr)) {
        Pairs++;
        if (Ent != NULL) {
          Ent[0] = (Ent[0] & 0x00FFFFFFU) | (2U << 24);
          Ent[3] = QHEE_DSPS_OVL_CAND | EarlierNo;
        }

        break;
      }

      EarlierNo++;
    }

    Need++;                                 // every candidate that overlaps no valid SMR needs a slot
  }

  Out[QHEE_DSPS_DT_REC + 5] = Overlap;      // 
  Out[QHEE_DSPS_DT_REC + 6] = Pairs;
  Out[QHEE_DSPS_DT_REC + 7] = Free;
  Out[QHEE_DSPS_DT_REC + 8] = Top;
  Out[QHEE_DSPS_DT_REC + 9] = Need;
  if ((Overlap != 0) || (Pairs != 0)) {
    Out[4] = 0;
    Out[5] = Overlap + Pairs;
    Out[6] = 0;
    QheeDspsFinish (Gr0, Num, 9);           // refused, an overlap (nothing written)
    return;
  }

  if ((Need > Free) || (Top >= QHEE_DSPS_QCSMMU_SMRS)) {
    Out[4] = 0;
    Out[5] = Overlap;
    Out[6] = (Need > Free) ? (Need - Free) : 0;
    QheeDspsFinish (Gr0, Num, 8);           // refused: would need an SMR index >= 128 (nothing written)
    return;
  }

  //
  // 2. The bank: 61 down to 57, unused (GR1 CBAR 0x00020000 at EL2) and named
  //    by no valid S2CR (same test as UsbSid0.c).
  //
  Page   = ((Idr1 & BIT31) != 0) ? 0x10000ULL : 0x1000ULL;
  Cb0    = QHEE_SMMU_GR0 + Page * (2ULL << ((Idr1 >> 28) & 7));
  Attr   = QheeDeviceAttrIndex ();
  MapGr1 = QheeTmpMap (QHEE_SMMU_GR0 + Page, Attr);
  if (MapGr1 == 0) {
    QheeDspsFinish (Gr0, Num, 5);
    return;
  }

  Bank = 0;
  for (Index = QHEE_DSPS_BANK_TOP; (Index >= QHEE_DSPS_BANK_LOW) && (Bank == 0); Index--) {
    if (Gr0[(Page / 4) + Index] != 0x00020000U) {   // GR1 CBAR: 0x00020000 is an unused bank at EL2
      continue;
    }

    Routed = FALSE;
    for (Other = 0; (Other < Num) && !Routed; Other++) {
      Routed = (BOOLEAN)(((Gr0[(0x800 / 4) + Other] & 0x80000000U) != 0) &&
                         ((Gr0[(0xC00 / 4) + Other] & 0x300FFU) == Index));
    }

    if (!Routed) {
      Bank = Index;
    }
  }

  if (Bank == 0) {
    if (MapGr1 == 2) {
      QheeTmpUnmapAll ();
    }

    QheeDspsFinish (Gr0, Num, 4);
    return;
  }

  if (Bank >= QHEE_DSPS_QCSMMU_CBS) {       // qcsmmu8250 limit (cannot happen with 61..57; checked anyway)
    if (MapGr1 == 2) {
      QheeTmpUnmapAll ();
    }

    Out[7] = Bank;
    QheeDspsFinish (Gr0, Num, 8);           // refused: bank >= 64 (nothing written)
    return;
  }

  Out[7] = Bank;
  MapCb  = QheeTmpMap (Cb0 + Page * Bank, Attr);
  if (MapCb == 0) {
    if (MapGr1 == 2) {
      QheeTmpUnmapAll ();
    }

    QheeDspsFinish (Gr0, Num, 5);
    return;
  }

  OldSctlr                                       = QheeRead32 (Cb0 + Page * Bank);   // put back if nothing ends up routed here
 #if (QHEE_EL2_DSP_STREAMS & QHEE_DSPS_FAULT_BANK)
  QheeDspsFaultBank (Gr0, Page, Cb0 + Page * Bank, Bank, Out);   // translating, fault-only bank (header)
 #else
  *(volatile UINT32 *)(UINTN)(Cb0 + Page * Bank) = 0x000000E0U;   // SCTLR: M 0, as UsbSid0.c's bank (UEFI's bank 4)
  Gr0[(Page / 4) + Bank]                         = 0x0001F000U;   // GR1 CBAR: S1 translate / S2 bypass, as UsbSid0.c's bank
  __asm__ volatile ("dsb sy" ::: "memory");
 #endif

  //
  // 3. The entries, in table order, each into the highest invalid SMR slot
  //    from Num - 2 down to QHEE_DSPS_SLOT_LOW.
  //    Iteration 31: from Top (min(Num, 128) - 2) down to
  //    QHEE_DSPS_SLOT_FLOOR instead (qcsmmu8250 limit, file header).
  //    Iteration 37: QHEE's entries, then the selected DT entries
  //    (QheeRouteCand; was "Index < TabNum" with step 1's test written out).
  //
  Listed   = 0;
  Restored = 0;
  Overlap  = 0;
  NoSlot   = 0;
  for (Index = 0; Index < Total; Index++) {
    if (!QheeRouteCand (Tab, TabNum, Index, &Smr, &S2cr, &Word0)) {
      continue;
    }

    Ent = (Listed < QHEE_DSPS_LISTED) ? (Out + 16 + QHEE_DSPS_ENTRY_WORDS * Listed) : NULL;   // was QHEE_DSPS_ENTRIES
    Listed++;

    Other = QheeDspOverlap (Gr0, Num, Smr);
    if (Other != 0xFFFFFFFFU) {             // a second match would be a stream-match conflict (SMCFCFG)
      Overlap++;
      if (Ent != NULL) {
        Ent[0] = (Ent[0] & 0x00FFFFFFU) | (2U << 24);
        Ent[3] = 0x80000000U | Other;
      }

      continue;
    }

    Slot = 0xFFFFFFFFU;
    for (Other = Top + 1U; Other-- > QHEE_DSPS_SLOT_FLOOR; ) {   // Num - 2 down to QHEE_DSPS_SLOT_LOW
                                                                 // (Top down to QHEE_DSPS_SLOT_FLOOR; was
                                                                 // "Other = Num - 1; Other-- > QHEE_DSPS_SLOT_LOW")
      if ((Gr0[(0x800 / 4) + Other] & 0x80000000U) == 0) {
        Slot = Other;
        break;
      }
    }

    if (Slot == 0xFFFFFFFFU) {
      NoSlot++;
      if (Ent != NULL) {
        Ent[0] = (Ent[0] & 0x00FFFFFFU) | (3U << 24);
        Ent[3] = 0xFFFFFFFFU;
      }

      continue;
    }

    Gr0[(0xC00 / 4) + Slot] = Bank;                                  // S2CR: TYPE translate, CBNDX bank
    __asm__ volatile ("dsb sy" ::: "memory");
    Gr0[(0x800 / 4) + Slot] = Smr;                                   // SMR last: QHEE's valid, ID, MASK
                                                                     // (or the DT entry's SID, mask)
    __asm__ volatile ("dsb sy\n isb" ::: "memory");

    if ((Gr0[(0x800 / 4) + Slot] & 0x80000000U) != 0) {
      Restored++;
      Hdr[11 + Slot / 64] |= 1ULL << (Slot % 64);                    // EBS record: an SMR Windows starts with
      Hdr[4]++;
    }

    if (Ent != NULL) {
      Ent[0] = (Ent[0] & 0x00FFFFFFU) | ((((Gr0[(0x800 / 4) + Slot] & 0x80000000U) != 0) ? 1U : 4U) << 24);
      Ent[3] = Slot;
      Ent[4] = Gr0[(0x800 / 4) + Slot];
      Ent[5] = Gr0[(0xC00 / 4) + Slot];
    }
  }

  QheeSmmuClean (OP8_REC_SMMUEBS_BASE, OP8_REC_SMMUEBS_BASE + 0x80ULL);   // 0xC0001B40..0xC0001BBF, as UsbSid0.c

  if (Restored == 0) {                      // nothing routed to the bank: leave it as found (unused, CBAR 0x00020000)
    Gr0[(Page / 4) + Bank]                         = 0x00020000U;
    *(volatile UINT32 *)(UINTN)(Cb0 + Page * Bank) = OldSctlr;
    __asm__ volatile ("dsb sy\n isb" ::: "memory");
  }

  Out[4]  = Restored;
  Out[5]  = Overlap;
  Out[6]  = NoSlot;
  Out[8]  = QheeRead32 (Cb0 + Page * Bank);                      // SCTLR
  Out[9]  = Gr0[(Page / 4) + Bank];                              // GR1 CBAR
  Out[10] = QheeRead32 (Cb0 + Page * Bank + 0x58);               // FSR
  if ((MapGr1 == 2) || (MapCb == 2)) {
    QheeTmpUnmapAll ();
  }

  QheeDspsFinish (Gr0, Num, (Restored != 0) ? 6 : 7);
}

 #endif

//
// 2026-12-15: the video firmware's stream route, in its own file; it uses
// this file's SMMU helpers and the 'DSPS' record's last six words.
// Compiled only with QHEE_EL2_VENUS_FW.
//
#include "VenusRoute.inc"

//
// The USB-C controller's and PCIe2's stream routes, in their own file; it uses
// this file's SMMU helpers. Compiled only with QHEE_EL2_HOST_STREAMS.
//
#include "HostRoutes.inc"
