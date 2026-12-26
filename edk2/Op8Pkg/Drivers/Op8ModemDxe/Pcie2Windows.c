/* SPDX-License-Identifier: MIT */
// Pcie2Windows.c -- the modem's PCIe link: supplies, clocks, PHY, link training, configuration window, SMMU stream
// IDs, and the
// ACPI tables that show the root port to Windows.  Register use follows Linux (pcie-qcom.c, phy-qcom-qmp-pcie.c,
// sm8250.dtsi);
// the PHY sequence is the board's own device tree (Pcie2Phy.inc).
// Link record r[0..12] (O2MD words 16..28): 0 step (1 start, 2 modem reset, 3 power domain, 4 clocks, 5 PHY, 6 link,
// 7 endpoint,
// 8 done), 1 and 2 GDSC and clock votes as found, 3 gate that failed, 4 and 5 link status, 6 endpoint ID, 7 its command
// register, 8 its subsystem ID, 9..12 the same reads through the shifted configuration window.
#include <Uefi.h>
#include <Library/BaseLib.h>
#include "Pcie2Windows.h"
#include "Pcie2Regs.h"
#include "ModemReset.h"
#include "../../Library/Op8WifiLink/RadioSupply.h"

static EFI_BOOT_SERVICES *boot;

static UINT32 ReadReg(UINTN a) { return *(volatile UINT32 *)a; }

static VOID WriteReg(UINTN a, UINT32 v) {
  *(volatile UINT32 *)a = v;
  __asm__ volatile("dsb sy" ::: "memory");
}

static VOID ChangeBits(UINTN a, UINT32 clear, UINT32 set) { WriteReg(a, (ReadReg(a) & ~clear) | set); }

static BOOLEAN PollReg(UINTN a, UINT32 mask, UINT32 value, UINT32 usec) {
  for (UINT32 elapsed = 0; elapsed <= usec; elapsed += 10) {
    if ((ReadReg(a) & mask) == value)
      return TRUE;
    boot->Stall(10);
  }
  return FALSE;
}

static const UINT16 phy[][2] = {
#include "Pcie2Phy.inc"
};

static VOID GpioOut(UINT32 n, BOOLEAN high, UINT32 pull, UINT32 ma) {
  WriteReg(PIN(n) + 4, high ? 2 : 0);
  WriteReg(PIN(n), pull | ((ma / 2 - 1) << 6) | 0x200);
}

static BOOLEAN SetClockRate(UINTN cmd, UINT32 cfg) {
  if ((ReadReg(cmd + 4) & 0x71f) == cfg)
    return TRUE;
  ChangeBits(cmd + 4, 0x371f, cfg);
  ChangeBits(cmd, 0, 1);
  return PollReg(cmd, 1, 0, 2000);
}

static const struct {
  UINT32 enable, bit, status;
} gates[] = {{0x9000c, 1, 0x9000c},       {0x8d058, 1, 0x8d058},       {0x8c00c, 1, 0x8c00c},
             {0x6f034, 1, 0x6f034},       {0x52010, 1U << 14, 0x6028}, {0x52010, 1U << 13, 0x6024},
             {0x52010, 1U << 12, 0x601c}, {0x52010, 1U << 11, 0x6014}, {0x52010, 1U << 10, 0x6010}};

static BOOLEAN ConfigureWindow(BOOLEAN shifted) {
  WriteReg(ATU(4), 0);
  if (!PollReg(ATU(4), ENABLE, 0, 2000))
    return FALSE;
  WriteReg(ATU(0), 4);
  WriteReg(ATU(8), CONF(0));
  WriteReg(ATU(12), 0);
  WriteReg(ATU(16), CONF(shifted ? 0xfffff : 0xfff));
  WriteReg(ATU(20), shifted ? 0 : 0x01000000);
  WriteReg(ATU(24), 0);
  WriteReg(ATU(4), ENABLE | (shifted ? SHIFT : 0));
  return PollReg(ATU(4), ENABLE | SHIFT, ENABLE | (shifted ? SHIFT : 0), 2000);
}

static VOID PulseReset(UINTN reg) {
  WriteReg(reg, 1);
  boot->Stall(1000);
  WriteReg(reg, 0);
  boot->Stall(1000);
}

VOID StopPcie2Link(VOID) {
  GpioOut(85, FALSE, 1, 2);
  WriteReg(PHY(0xa40), 0);
  ChangeBits(PARF(0x40), 0, 1);
}

EFI_STATUS StartPcie2Link(EFI_BOOT_SERVICES *bs, UINT32 *r, BOOLEAN hold) {
  boot = bs;
  r[0] = 1;
  r[1] = ReadReg(GCC(0x6004));
  r[2] = ReadReg(GCC(0x52010));
  if ((r[1] & ENABLE) || !(r[1] & 1) || (r[2] & 0xfc00))
    return EFI_ALREADY_STARTED;
  // Nobody owns the modem yet. Require both of its handshake inputs low before taking it.
  // Never reset a modem already in mission.
  if ((ReadReg(PIN(1) + 4) | ReadReg(PIN(3) + 4)) & 1)
    return EFI_ALREADY_STARTED;
  GpioOut(57, FALSE, 0, 16);
  GpioOut(56, FALSE, 0, 16);
  EFI_STATUS s = ResetBoardModem(bs);
  if (EFI_ERROR(s))
    return s;
  GpioOut(56, TRUE, 0, 16);
  GpioOut(85, FALSE, 1, 2);
  WriteReg(PIN(86), 3 | (1U << 2));
  WriteReg(PIN(87), 3);
  boot->Stall(1000);
  r[0] = 2;
  if (EFI_ERROR(s = RadioVote("ldoa9", 1200, TRUE)) || EFI_ERROR(s = RadioVote("ldoa5", 880, TRUE)) ||
      EFI_ERROR(s = RadioBcm(TRUE)))
    return s;
  ChangeBits(GCC(0x6004), 1, 0);
  if (!PollReg(GCC(0x6004), ENABLE, ENABLE, 5000))
    return EFI_TIMEOUT;
  r[0] = 3;
  if (!SetClockRate(GCC(0x6038), 1) || !SetClockRate(GCC(0x6f014), 0x10b))
    return EFI_TIMEOUT;
  for (UINTN i = 0; i < sizeof(gates) / sizeof(gates[0]); i++) {
    ChangeBits(GCC(gates[i].enable), 0, gates[i].bit);
    if (!PollReg(GCC(gates[i].status), ENABLE, 0, 2000)) {
      r[3] = i + 1;
      return EFI_TIMEOUT;
    }
  }
  PulseReset(GCC(0x6000));
  PulseReset(GCC(0x1f01c));
  r[0] = 4;
  WriteReg(PARF(0x1000), 4);
  ChangeBits(PARF(0x20), 1U << 5, 0);
  ChangeBits(PARF(0x40), 1, 0);
  WriteReg(PARF(0x350), 0);
  WriteReg(PARF(0), 0x365e);
  ChangeBits(PARF(0x174), 0, 1U << 4);
  WriteReg(PARF(0x22c), 0);
  WriteReg(PARF(0x358), 0x4000000);
  ChangeBits(PARF(0x1a8), 0, ENABLE);
  for (UINTN i = 0; i < sizeof(phy) / sizeof(phy[0]); i++) {
    WriteReg(PHY(phy[i][0]), phy[i][1]);
    (void)ReadReg(PHY(phy[i][0]));
  }
  boot->Stall(1000);
  ChangeBits(GCC(0x52010), 0, 1U << 15);
  s = EFI_TIMEOUT;
  if (!PollReg(PHY(0xa14), 1U << 6, 0, 11000))
    goto done;
  r[0] = 5;
  boot->Stall(10000);
  GpioOut(85, TRUE, 1, 2);
  boot->Stall(1000);
  ChangeBits(DBI(0x80c), 0x1f00, 1U << 8);
  ChangeBits(DBI(0x890), 1, 0);
  ChangeBits(DBI(0x8bc), 0, 1);
  WriteReg(DBI(0x154), 0x55555555);
  ChangeBits(DBI(0x8bc), 1, 0);
  ChangeBits(DBI(0xa0), 0xf, 2);
  ChangeBits(DBI(0x78), 0x7000, 5U << 12);
  ChangeBits(PARF(0x1b0), 0, 1U << 8);
  for (UINT32 i = 0; i < 201; i++) {
    boot->Stall(5000);
    r[4] = ReadReg(DBI(0xf28));
    r[5] = ReadReg(DBI(0x80));
    if ((r[4] & 0x400) && (r[5] & (1U << 29)) && ReadReg(DBI(0)) != 0xffffffff)
      break;
    if (i == 200)
      goto done;
  }
  r[0] = 6;
  if (!ConfigureWindow(FALSE))
    goto done;
  ChangeBits(DBI(0x70c), 0, 1U << 15);
  WriteReg(DBI(0xb40), 0x14);
  for (UINT32 i = 0; i < 1001; i++) {
    r[6] = ReadReg(CONF(0));
    if (r[6] != 0xffffffff)
      break;
    boot->Stall(1000);
  }
  s = EFI_UNSUPPORTED;
  if (r[6] != SDX55)
    goto done;
  r[7] = ReadReg(CONF(4)) & 0xffff;
  r[8] = ReadReg(CONF(0x2c));
  if (r[7] & 4)
    goto done;
  r[0] = 7;
  // Windows derives the BDF from ECAM address bits. Compare the very same
  // function before and after CFG-shift, with all endpoint registers read-only.
  if (!ConfigureWindow(TRUE))
    goto done;
  r[9] = ReadReg(CONF(0));
  r[10] = ReadReg(CONF(4)) & 0xffff;
  r[11] = ReadReg(CONF(0x2c));
  if (!ConfigureWindow(FALSE))
    goto done;
  r[12] = ReadReg(CONF(0));
  if (r[9] == SDX55 && r[10] == r[7] && r[11] == r[8] && r[12] == SDX55) {
    r[0] = 8;
    s = EFI_SUCCESS;
    if (hold) {
      if (ConfigureWindow(TRUE) && ReadReg(CONF(0)) == SDX55 && (ReadReg(CONF(4)) & 4) == 0)
        return EFI_SUCCESS;
      s = EFI_DEVICE_ERROR;
    }
  }
done:
  StopPcie2Link();
  return s;
}

EFI_STATUS ProbePcie2(EFI_BOOT_SERVICES *bs, UINT32 *r) { return StartPcie2Link(bs, r, FALSE); }

// The hand-over to Windows.
#include <Protocol/AcpiTable.h>
#include "Pcie2Tables.inc"

EFI_STATUS MapModemApertures(UINT64 *);
VOID FindModemDxe(EFI_SYSTEM_TABLE *);
UINT32 modemState[32];

// 0 stage, 1 status, 2 SCR0, 3 IDR0, 4 matching SMR count, 5 table enable,
// 6 BDF01 entry, 7 root class, 8 buses, 9 BAR aperture enable, 10 endpoint
// class/revision, 11 endpoint PCI command, 12 map status, 13/14 table status.
static BOOLEAN ModemStreamsBlocked(VOID) {
  const UINTN global = 0x15000000UL;
  UINT32 control = ReadReg(global), identity = ReadReg(global + 0x20);
  modemState[2] = control;
  modemState[3] = identity;
  if ((identity != 0x4c017e57 && identity != 0x7c017e96) || // EL1: 87 groups; EL2: 150
      (control & ((1U << 10) | 8 | 1)) != (1U << 10))
    return FALSE;
  UINT32 matches = 0;
  for (UINT32 i = 0; i < (identity & 0xff); i++) {
    UINT32 rule = ReadReg(global + 0x800 + 4 * i);
    if (!(rule & ENABLE))
      continue;
    UINT32 mask = (rule >> 16) & 0x7fff;
    if ((((rule ^ 0x1d00) & 0x7fff) & ~(mask | 1U)) == 0)
      matches++;
  }
  modemState[4] = matches;
  return matches == 0;
}

static BOOLEAN ConfigureModemRoot(VOID) {
  // Fixed device-tree RID->SID pairs, PCIe2 has a separate PARF from PCIe0.
  // Start from the reset port only. Allow no stale entries for other RIDs.
  for (UINT32 i = 0; i < 256; i++)
    WriteReg(PARF(0x2000 + 4 * i), 0);
  const UINT32 ep = 0x01000100; // CRC8(01:00)=0x15; relative SID = 1
  WriteReg(PARF(0x2000 + 4 * 0x15), ep);
  ChangeBits(PARF(0x2c00), 1, 0);
  modemState[5] = ReadReg(PARF(0x2c00));
  modemState[6] = ReadReg(PARF(0x2000 + 4 * 0x15));
  if ((modemState[5] & 1) || modemState[6] != ep)
    return FALSE;
  for (UINT32 i = 0; i < 256; i++) {
    if (ReadReg(PARF(0x2000 + 4 * i)) != (i == 0x15 ? ep : 0))
      return FALSE;
  }
  ChangeBits(DBI(0x8bc), 0, 1);
  WriteReg(DBI(8), (ReadReg(DBI(8)) & 0xff) | 0x06040000);
  ChangeBits(DBI(0x8bc), 1, 0);
  WriteReg(DBI(0x18), (ReadReg(DBI(0x18)) & 0xff000000) | 0x00010100);
  // Configure only the root's outbound BAR window. The OS assigns endpoint BARs.
  WriteReg(ATU(0x204), 0);
  if (!PollReg(ATU(0x204), ENABLE, 0, 2000))
    return FALSE;
  WriteReg(ATU(0x200), 0);
  WriteReg(ATU(0x208), 0x64300000);
  WriteReg(ATU(0x20c), 0);
  WriteReg(ATU(0x210), 0x67ffffff);
  WriteReg(ATU(0x214), 0x64300000);
  WriteReg(ATU(0x218), 0);
  WriteReg(ATU(0x204), ENABLE);
  if (!PollReg(ATU(0x204), ENABLE, ENABLE, 2000))
    return FALSE;
  modemState[7] = ReadReg(DBI(8));
  modemState[8] = ReadReg(DBI(0x18));
  modemState[9] = ReadReg(ATU(0x204));
  modemState[10] = ReadReg(CONF(8));
  modemState[11] = ReadReg(CONF(4)) & 0xffff;
  return (modemState[7] >> 8) == 0x060400 && (modemState[8] & 0xffffff) == 0x010100 && ReadReg(CONF(0)) == SDX55 &&
         !(modemState[11] & 4) && ModemStreamsBlocked();
}

EFI_STATUS InstallModemRoot(EFI_BOOT_SERVICES *bs, EFI_SYSTEM_TABLE *st) {
  EFI_GUID id = EFI_ACPI_TABLE_PROTOCOL_GUID;
  EFI_ACPI_TABLE_PROTOCOL *tables = NULL;
  UINT64 mapping[12] = {0};
  UINTN mcfgKey = 0, rootKey = 0;
  modemState[0] = 1;
  EFI_STATUS status = bs->LocateProtocol(&id, NULL, (VOID **)&tables);
  if (EFI_ERROR(status))
    goto finish;
  FindModemDxe(st);
  status = MapModemApertures(mapping);
  modemState[12] = (UINT32)status;
  if (EFI_ERROR(status))
    goto finish;
  modemState[0] = 2;
  if (!ModemStreamsBlocked()) {
    status = EFI_ACCESS_DENIED;
    goto finish;
  }
  modemState[0] = 3;
  status = StartPcie2Link(bs, &modemState[16], TRUE);
  if (EFI_ERROR(status))
    goto finish;
  modemState[0] = 4;
  if (!ConfigureModemRoot()) {
    status = EFI_DEVICE_ERROR;
    goto stop;
  }
  modemState[0] = 5;
  status = tables->InstallAcpiTable(tables, (VOID *)modemMcfg, sizeof(modemMcfg), &mcfgKey);
  modemState[13] = (UINT32)status;
  if (EFI_ERROR(status))
    goto stop;
  status = tables->InstallAcpiTable(tables, (VOID *)modemRoot, sizeof(modemRoot), &rootKey);
  modemState[14] = (UINT32)status;
  if (EFI_ERROR(status)) {
    EFI_STATUS undo = tables->UninstallAcpiTable(tables, mcfgKey);
    if (EFI_ERROR(undo))
      status = undo;
    goto stop;
  }
  modemState[0] = 6;
  goto finish;
stop:
  StopPcie2Link();
finish:
  modemState[1] = (UINT32)status;
  return status;
}

VOID PublishModemHandoff(EFI_BOOT_SERVICES *bs) {
  EFI_GUID id = EFI_ACPI_TABLE_PROTOCOL_GUID;
  EFI_ACPI_TABLE_PROTOCOL *tables = NULL;
  if (EFI_ERROR(bs->LocateProtocol(&id, NULL, (VOID **)&tables)))
    return;
  UINT8 table[36 + sizeof(modemState)] = {'O', '2', 'M', 'D', 36 + sizeof(modemState),
                                          0,   0,   0,   1,   0,
                                          'O', 'P', '8', ' ', ' ',
                                          ' ', 'S', 'D', 'X', '5',
                                          '5', 'C', 'F', 'G', 1,
                                          0,   0,   0,   'O', 'P',
                                          '8', ' ', 1,   0,   0,
                                          0};
  bs->CopyMem(table + 36, modemState, sizeof(modemState));
  UINT8 checksum = 0;
  for (UINTN i = 0; i < sizeof(table); i++)
    checksum += table[i];
  table[9] = (UINT8)(0 - checksum);
  UINTN key = 0;
  tables->InstallAcpiTable(tables, table, sizeof(table), &key);
}
