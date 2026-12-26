/* SPDX-License-Identifier: MIT */
// MapModem.c -- declare only PCIe2's register ranges in DXE's memory map. A range that somebody owns, or an attribute
// that is refused, stops the bring-up.
#include <Uefi.h>
#include <Pi/PiDxeCis.h>
#include <Guid/DxeServices.h>
#include "MapModem.h"

static EFI_DXE_SERVICES *ds;

VOID FindModemDxe(EFI_SYSTEM_TABLE *st) {
  EFI_GUID g = DXE_SERVICES_TABLE_GUID;
  ds = NULL;
  for (UINTN i = 0; i < st->NumberOfTableEntries; i++) {
    UINT8 *a = (VOID *)&g, *b = (VOID *)&st->ConfigurationTable[i].VendorGuid;
    UINTN j = 0;
    for (; j < 16 && a[j] == b[j]; j++) {
    }
    if (j == 16) {
      ds = st->ConfigurationTable[i].VendorTable;
      break;
    }
  }
}

static BOOLEAN IsMapped(UINTN addr, UINT64 *described) {
  UINT64 el, pr, pw;
  __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
  if (el == 4) {
    __asm__ volatile("at s1e1r,%1; isb; mrs %0,par_el1" : "=r"(pr) : "r"(addr) : "memory");
    __asm__ volatile("at s1e1w,%1; isb; mrs %0,par_el1" : "=r"(pw) : "r"(addr) : "memory");
  } else if (el == 8) {
    __asm__ volatile("at s1e2r,%1; isb; mrs %0,par_el1" : "=r"(pr) : "r"(addr) : "memory");
    __asm__ volatile("at s1e2w,%1; isb; mrs %0,par_el1" : "=r"(pw) : "r"(addr) : "memory");
  } else {
    return FALSE;
  }
  *described = pw;
  return !(pr & 1) && !(pw & 1) && (pr & 0x0000fffffffff000ULL) == addr && (pw & 0x0000fffffffff000ULL) == addr;
}

EFI_STATUS MapModemApertures(UINT64 out[12]) {
  static CONST struct {
    UINTN start, len;
  } ranges[] = {
      {0x01c10000, 0x3000}, {0x01c16000, 0x2000}, {0x64000000, 0x1000}, {0x64001000, 0x1000}, {0x64100000, 0x1000}};

  if (!ds || ds->Hdr.Signature != DXE_SERVICES_SIGNATURE)
    return EFI_NOT_FOUND;
  for (UINTN i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
    UINTN addr = ranges[i].start, len = ranges[i].len;
    for (UINTN off = 0; off < len; off += 4096) {
      UINTN page = addr + off;
      out[0] = i;
      out[1] = page;
      EFI_GCD_MEMORY_SPACE_DESCRIPTOR d;
      EFI_STATUS s = ds->GetMemorySpaceDescriptor(page, &d);
      out[2] = s;
      if (EFI_ERROR(s))
        return s;
      out[3] = d.GcdMemoryType;
      out[4] = d.Capabilities;
      out[5] = d.Attributes;
      if (d.BaseAddress > page || d.Length < 4096 || page - d.BaseAddress > d.Length - 4096)
        return EFI_UNSUPPORTED;
      if (d.GcdMemoryType != EfiGcdMemoryTypeNonExistent && d.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo)
        return EFI_ACCESS_DENIED;
      if (d.ImageHandle || d.DeviceHandle || (d.Attributes & (EFI_MEMORY_RO | EFI_MEMORY_RP)))
        return EFI_ACCESS_DENIED;
      if (d.GcdMemoryType == EfiGcdMemoryTypeMemoryMappedIo && IsMapped(page, &out[6]))
        continue;
      if (d.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
        s = ds->AddMemorySpace(EfiGcdMemoryTypeMemoryMappedIo, page, 4096, EFI_MEMORY_UC | EFI_MEMORY_XP);
        out[7] = s;
        if (EFI_ERROR(s))
          return s;
      } else if (d.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo || d.ImageHandle || d.DeviceHandle ||
                 (d.Attributes & (EFI_MEMORY_RO | EFI_MEMORY_RP))) {
        return EFI_ACCESS_DENIED;
      }
      s = ds->SetMemorySpaceAttributes(page, 4096, EFI_MEMORY_UC | EFI_MEMORY_XP);
      out[8] = s;
      if (EFI_ERROR(s))
        return s;
      if (!IsMapped(page, &out[9]))
        return EFI_NO_MAPPING;
    }
  }
  out[10] = 1;
  return EFI_SUCCESS;
}

BOOLEAN ModemPageMapped(UINTN page) {
  UINT64 v;
  return IsMapped(page, &v);
}
