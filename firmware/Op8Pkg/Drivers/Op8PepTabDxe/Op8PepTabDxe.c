/* SPDX-License-Identifier: MIT */
// Intercept the board power table installation and record the firmware-to-PEP handoff.
// Requires generated Tables.h and M1LeaseBytes.inc for a matching local firmware build.
// The input tables, OEM protocols and firmware binaries are external dependencies.
#include <Uefi.h>
#include <Protocol/AcpiTable.h>
#include "EFIClock.h"
#include "Tables.h"

static EFI_BOOT_SERVICES *services;
static EFI_ACPI_TABLE_PROTOCOL *acpi;
static EFI_ACPI_TABLE_INSTALL_ACPI_TABLE installTable;
static EFI_CLOCK_PROTOCOL *clocks;
static EFI_CLOCK_ENABLE enableClock;
static EFI_POWER_DOMAIN_ENABLE enableDomain;
static UINTN m1Clock, m1Domain;
static BOOLEAN sampled, finished;
static UINT32 record[16];

#include "Lease.inc"

#ifdef OP8_ARC
// CX and MX at level 256 through the firmware's own RPMh protocol, as BDS does for CX (CxVote.c).  Its private cache is
// not read: the bandwidth slots stay zero (DisplayFloor.inc without OP8_SCAN_BCM).
#include "ArcFloor.c"
#else
// No rail votes and no look into the RPMh driver's cache: every slot of M1LEASE1 stays zero.
static CONST UINT32 zeros[16];
CONST VOID *Op8ArcHandoff(VOID) { return zeros; }
CONST UINT32 *Op8ArcPrior(VOID) { return zeros; }
VOID Op8DisplayFloor(EFI_BOOT_SERVICES *bs, UINT32 *a, UINT32 *b, UINT32 *c, UINT32 *d, UINT32 *e, UINT32 *f) {
  bs->SetMem(a, 14 * 4, 0);
  bs->SetMem(b, 18 * 4, 0);
  bs->SetMem(c, 14 * 4, 0);
  bs->SetMem(d, 20 * 4, 0);
  bs->SetMem(e, 16 * 4, 0);
  bs->SetMem(f, 64 * 4, 0);
}
#endif

static VOID Seal(UINT8 *table, UINTN bytes) {
  UINT8 sum = 0;
  table[9] = 0;
  for (UINTN i = 0; i < bytes; i++) {
    sum += table[i];
  }
  table[9] = (UINT8)(0 - sum);
}

// The table without its checksum and without the marker address must be the one the 19-entry table was made from.
static BOOLEAN Known(CONST UINT8 *table, UINTN bytes, UINT64 *marker) {
  UINT32 crc = 0;
  UINT8 *copy = NULL;

  record[7] = (UINT32)bytes;
  if (bytes != OP8_OLD_BYTES || EFI_ERROR(services->AllocatePool(EfiBootServicesData, bytes, (VOID **)&copy))) {
    return FALSE;
  }
  services->CopyMem(copy, (VOID *)table, bytes);
  services->CopyMem(marker, copy + OP8_OLD_MARKER, 8);
  services->SetMem(copy + OP8_OLD_MARKER, 8, 0);
  copy[9] = 0;
  EFI_STATUS s = services->CalculateCrc32(copy, bytes, &crc);
  services->FreePool(copy);
  record[8] = crc;
  return !EFI_ERROR(s) && crc == OP8_OLD_CRC && *marker && !(*marker & 0xff);
}

#ifdef OP8_GPU587
static BOOLEAN IsGpuTable(CONST UINT8 *t, UINTN bytes) {
  static CONST CHAR8 id[8] = { 'O', 'P', '8', 'G', 'P', 'U', '3', 'D' };
  for (UINTN i = 0; i < 8; i++) {
    if (t[16 + i] != (UINT8)id[i]) {
      return FALSE;
    }
  }
  return !record[14];
}

// BDS's table must be, without the checksum and the revision, the one the differences were made from; the result is checked too.
static EFI_STATUS InstallGpu(EFI_ACPI_TABLE_PROTOCOL *This, VOID *table, UINTN bytes, UINTN *key) {
  UINT8 *copy = NULL, *made = NULL;
  UINT32 revision = 0, crc = 0;
  UINTN at = 0;
  EFI_STATUS s = EFI_INCOMPATIBLE_VERSION;

  record[14] = 1;
  if (bytes == OP8_GPU_BYTES && !EFI_ERROR(services->AllocatePool(EfiBootServicesData, bytes, (VOID **)&copy))) {
    services->CopyMem(copy, table, bytes);
    services->CopyMem(&revision, copy + OP8_GPU_REVISION, 4);
    services->SetMem(copy + OP8_GPU_REVISION, 4, 0);
    copy[9] = 0;
    services->CalculateCrc32(copy, bytes, &record[15]);
    if (record[15] == OP8_GPU_CRC && revision && revision != 0xcafef00du &&
        !EFI_ERROR(services->AllocatePool(EfiBootServicesData, OP8_GPU587_BYTES, (VOID **)&made))) {
      for (UINTN i = 0; i < sizeof(gpuSteps) / sizeof(gpuSteps[0]); i++) {   // from, bytes; from >= OP8_GPU_BYTES: new bytes
        UINT32 from = gpuSteps[i][0], n = gpuSteps[i][1];
        services->CopyMem(made + at, from < OP8_GPU_BYTES ? copy + from : (UINT8 *)gpuNew + (from - OP8_GPU_BYTES), n);
        at += n;
      }
      made[9] = 0;
      services->CalculateCrc32(made, at, &crc);
      if (at == OP8_GPU587_BYTES && crc == OP8_GPU587_CRC) {
        services->CopyMem(made + OP8_GPU587_REVISION, &revision, 4);
        Seal(made, at);
        s = installTable(This, made, at, key);
      }
      services->FreePool(made);
    }
    services->FreePool(copy);
  }
  if (!EFI_ERROR(s)) {
    record[14] |= 2;
    return s;
  }
  return installTable(This, table, bytes, key);
}
#endif

static EFI_STATUS EFIAPI InstallHook(EFI_ACPI_TABLE_PROTOCOL *This, VOID *table, UINTN bytes, UINTN *key) {
  static CONST CHAR8 id[8] = { 'O', 'P', '8', 'G', 'M', 'U', '1', ' ' };
  CONST UINT8 *t = table;
  UINT64 marker = 0;

#ifdef OP8_GPU587
  if (t && bytes >= 36 && IsGpuTable(t, bytes)) {
    return InstallGpu(This, table, bytes, key);
  }
#endif
  if (!t || bytes < 36 || (record[0] & 2)) {
    return installTable(This, table, bytes, key);
  }
  for (UINTN i = 0; i < 8; i++) {
    if (t[16 + i] != (UINT8)id[i]) {
      return installTable(This, table, bytes, key);
    }
  }
  record[0] |= 2;
  if (!Known(t, bytes, &marker)) {
    record[1] = (UINT32)EFI_INCOMPATIBLE_VERSION;
    return installTable(This, table, bytes, key);
  }
  services->CopyMem(pepTable + OP8_NEW_MARKER, &marker, 8);
  Seal(pepTable, sizeof(pepTable));
  EFI_STATUS s = installTable(This, pepTable, sizeof(pepTable), key);
  if (EFI_ERROR(s)) {
    record[1] = (UINT32)s;
    return installTable(This, table, bytes, key);
  }
  record[0] |= 4;
  Op8PublishM1(services, TRUE, 0);
  return s;
}

static EFI_STATUS EFIAPI DomainHook(EFI_CLOCK_PROTOCOL *This, UINTN id);

#define STEPS 0xC0001200u
#define APSS_WDT 0x17C10000u

static VOID Step(UINT32 n, UINT32 value) {
  volatile UINT32 *r = (volatile UINT32 *)(UINTN)STEPS;
  r[0] = 0x32425450u;   // 'PTB2'
  r[1] = n;
  r[1 + n] = value;
  __asm__ volatile("dsb sy\n dc civac, %0\n dsb sy" ::"r"(r) : "memory");
}

static VOID Dog(UINT32 seconds) {   // Wdog.c's order; 0 turns it off again, Op8El2Dxe starts its own later
  volatile UINT32 *w = (volatile UINT32 *)(UINTN)APSS_WDT;
  w[0x08 / 4] = 0;
  __asm__ volatile("dsb sy" ::: "memory");
  w[0x04 / 4] = 1;
  if (seconds) {
    w[0x10 / 4] = seconds * 32768u;
    w[0x14 / 4] = seconds * 32768u;
    __asm__ volatile("dsb sy" ::: "memory");
    w[0x08 / 4] = 1;
  }
  __asm__ volatile("dsb sy" ::: "memory");
}

static VOID TryTcu(VOID) {
  volatile UINT32 *domain = (volatile UINT32 *)(UINTN)0x0017d068u;
  record[10] = Op8ReadM1(0x0017d02cu);
  record[11] = Op8ReadM1(0x0017d068u);
  if (record[11] != 1u) {
    return;
  }
  *domain = 0;
  for (UINTN i = 0; i < 200; i++) {
    record[12] = Op8ReadM1(0x0017d068u);
    if (record[12] & 0x80000000u) {
      break;
    }
    services->Stall(100);
  }
  if (!(record[12] & 0x80000000u)) {
    *domain = 1;
  }
  record[13] = Op8ReadM1(0x0017d068u);
  record[0] |= 0x80;
}

static EFI_STATUS EFIAPI ClockHook(EFI_CLOCK_PROTOCOL *This, UINTN id) {
  BOOLEAN first = id == m1Clock && !sampled;
  if (first) {
    sampled = TRUE;
    Dog(20);
    Step(1, 0);
#ifdef OP8_ARC
    record[9] = (UINT32)Op8HoldFabric(services);
    if (!record[9]) {
      record[0] |= 0x40;
    }
#endif
    Step(2, record[9]);
    Op8MmuBegin();
    record[0] |= 8;
    record[2] = Op8BeforeM1Clk;
    record[3] = Op8BeforeM1Gds;
  }
  EFI_STATUS s = enableClock(This, id);
  if (first) {
    Step(3, (UINT32)s);
    if (!EFI_ERROR(s)) {
      TryTcu();
      Step(4, record[12]);
      DomainHook(clocks, m1Domain);
      Step(5, record[5]);
    }
    Dog(0);
    Step(6, record[0]);
  }
  return s;
}

static VOID Publish(VOID) {
  UINT8 table[36 + sizeof(record)];
  UINTN key = 0;
  UINT32 n = sizeof(table);

  services->SetMem(table, sizeof(table), 0);
  services->CopyMem(table, "O2PT", 4);
  services->CopyMem(table + 4, &n, 4);
  table[8] = 1;
  services->CopyMem(table + 10, "OP8MU ", 6);
  services->CopyMem(table + 16, "OP8PTAB1", 8);
  table[24] = 1;
  services->CopyMem(table + 28, "OP8M", 4);
  table[32] = 1;
  services->CopyMem(table + 36, record, sizeof(record));
  Seal(table, sizeof(table));
  installTable(acpi, table, sizeof(table), &key);
}

static EFI_STATUS EFIAPI DomainHook(EFI_CLOCK_PROTOCOL *This, UINTN id) {
  EFI_STATUS s = enableDomain(This, id);
  if (id != m1Domain || finished) {
    return s;
  }
  finished = TRUE;
  if (!EFI_ERROR(s)) {
    record[0] |= 0x10;
  }
  Op8MmuEnd(sampled, !EFI_ERROR(s));
  record[4] = Op8ReadM1(0x0017d000u);
  record[5] = Op8ReadM1(0x0017d03cu);
  record[6] = Op8LeaseBits();
  Op8PublishM1(services, FALSE, record[6]);
  if (Op8PowerTableInstalled()) {
    record[0] |= 0x20;
  }
  Publish();
  return s;
}

EFI_STATUS EFIAPI Entry(EFI_HANDLE image, EFI_SYSTEM_TABLE *st) {
  EFI_GUID tableId = EFI_ACPI_TABLE_PROTOCOL_GUID;
  EFI_GUID clockId = EFI_CLOCK_PROTOCOL_GUID;
  EFI_STATUS s;

  (VOID)image;
  services = st->BootServices;
  s = services->LocateProtocol(&tableId, NULL, (VOID **)&acpi);   // both in the DEPEX
  if (EFI_ERROR(s)) {
    return s;
  }
  s = services->LocateProtocol(&clockId, NULL, (VOID **)&clocks);
  if (EFI_ERROR(s)) {
    return s;
  }
  if (!acpi || !acpi->InstallAcpiTable || !clocks || (clocks->Version >> 16) != 1 || !clocks->GetClockID ||
      !clocks->EnableClock || !clocks->GetClockPowerDomainID || !clocks->EnableClockPowerDomain ||
      EFI_ERROR(clocks->GetClockID(clocks, "gcc_hlos1_vote_gpu_smmu_clk", &m1Clock)) ||
      EFI_ERROR(clocks->GetClockPowerDomainID(clocks, "gcc_hlos1_vote_gpu_smmu_gds", &m1Domain))) {
    return EFI_UNSUPPORTED;
  }
  installTable = acpi->InstallAcpiTable;
  enableClock = clocks->EnableClock;
  enableDomain = clocks->EnableClockPowerDomain;
  acpi->InstallAcpiTable = InstallHook;
  clocks->EnableClock = ClockHook;
  clocks->EnableClockPowerDomain = DomainHook;
  record[0] = 1;
  return EFI_SUCCESS;
}

#include "VideoPilFloor.inc"
