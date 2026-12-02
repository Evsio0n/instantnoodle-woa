// SPDX-License-Identifier: MIT
// PM8150B USBIN and charge-state observers for the IN2010 PMIC arbiter v5.
#include "BatteryGauge.h"

#define ARB_CORE 0x0c440000ULL
#define ARB_CFG  0x0c40a000ULL
#define OBS_BASE 0x0e600000U

static UINT32 Read32(UINTN Address)
{
  return *(volatile UINT32 *)Address;
}

static EFI_STATUS FindObserver(UINT32 Peripheral, UINT32 *Observer)
{
  UINT32 fallback = 0;
  if ((Read32(ARB_CORE) >> 28) != 5)
    return EFI_UNSUPPORTED;
  for (UINT32 i = 0; i < 512; ++i) {
    UINT32 map = Read32(ARB_CORE + 0x900 + 4 * i);
    if (map == 0 || ((map >> 8) & 0xfff) != Peripheral)
      continue;
    UINT32 address = OBS_BASE + 0x80 * i;
    if ((Read32(ARB_CFG + 0x700 + 4 * i) & 7) == 0) {
      *Observer = address;
      return EFI_SUCCESS;
    }
    if (fallback == 0)
      fallback = address;
  }
  if (fallback == 0)
    return EFI_NOT_FOUND;
  *Observer = fallback;
  return EFI_SUCCESS;
}

static EFI_STATUS ReadByte(EFI_BOOT_SERVICES *Boot, UINT32 Observer, UINT8 Offset, UINT8 *Value)
{
  *(volatile UINT32 *)(UINTN)Observer = (1U << 27) | ((UINT32)Offset << 4);
  for (UINTN n = 0; n < 2000; ++n) {
    UINT32 state = Read32(Observer + 8);
    if (state & 0xe)
      return EFI_DEVICE_ERROR;
    if (state & 1) {
      *Value = (UINT8)Read32(Observer + 0x18);
      return EFI_SUCCESS;
    }
    Boot->Stall(1);
  }
  return EFI_TIMEOUT;
}

EFI_STATUS ReadChargerSources(EFI_BOOT_SERVICES *Boot, POWER_SAMPLE *Sample)
{
  EFI_STATUS status = FindObserver(0x213, &Sample->usbObserver);
  if (!EFI_ERROR(status))
    status = FindObserver(0x210, &Sample->chargerObserver);
  if (!EFI_ERROR(status))
    status = ReadByte(Boot, Sample->usbObserver, 0x10, &Sample->usbin);
  if (!EFI_ERROR(status))
    status = ReadByte(Boot, Sample->chargerObserver, 6, &Sample->charger);
  return status;
}
