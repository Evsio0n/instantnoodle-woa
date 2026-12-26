// SPDX-License-Identifier: MIT
// Samsung S6SY771 on the IN2010. Firmware owns reset and power.
#include <Library/Sy771HandoffLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

enum { Sda = 36, Scl = 37, Reset = 38, Irq = 39 };
enum { InputOutput = 4, OutputEnable = BIT9, OutputHigh = BIT1 };

STATIC UINTN PinBase (UINTN Pin) {
  return 0x0F500000U + Pin * 0x1000U;
}

STATIC VOID DriveLine (UINTN Pin, BOOLEAN Release) {
  if (!Release) {
    MmioWrite32 (PinBase (Pin) + InputOutput, 0);
  }
  MmioWrite32 (PinBase (Pin), Release ? 0 : OutputEnable);
  MicroSecondDelay (4);
}

STATIC BOOLEAN IsHigh (UINTN Pin) {
  return (MmioRead32 (PinBase (Pin) + InputOutput) & BIT0) != 0;
}

STATIC BOOLEAN ReleaseClock (VOID) {
  DriveLine (Scl, TRUE);
  for (UINTN Attempt = 0; Attempt < 1000; Attempt++) {
    if (IsHigh (Scl)) {
      return TRUE;
    }
    MicroSecondDelay (1);
  }
  return FALSE;
}

STATIC BOOLEAN StartBus (VOID) {
  DriveLine (Sda, TRUE);
  if (!ReleaseClock () || !IsHigh (Sda)) {
    return FALSE;
  }
  DriveLine (Sda, FALSE);
  DriveLine (Scl, FALSE);
  return TRUE;
}

STATIC BOOLEAN ClockBit (BOOLEAN Release, UINT8 *Sample) {
  DriveLine (Sda, Release);
  if (!ReleaseClock ()) {
    return FALSE;
  }
  *Sample = (UINT8) IsHigh (Sda);
  DriveLine (Scl, FALSE);
  return TRUE;
}

STATIC BOOLEAN WriteByte (UINT8 Byte) {
  UINT8 Sample;
  for (UINTN Bit = 0; Bit < 8; Bit++, Byte <<= 1) {
    if (!ClockBit ((Byte & BIT7) != 0, &Sample)) {
      return FALSE;
    }
  }
  return ClockBit (TRUE, &Sample) && Sample == 0;
}

STATIC BOOLEAN ReadByte (UINT8 *Value, BOOLEAN Last) {
  UINT8 Byte = 0;
  UINT8 Sample;
  for (UINTN Bit = 0; Bit < 8; Bit++) {
    if (!ClockBit (TRUE, &Sample)) {
      return FALSE;
    }
    Byte = (UINT8) ((Byte << 1) | Sample);
  }
  *Value = Byte;
  return ClockBit (Last, &Sample);
}

STATIC BOOLEAN Transfer (UINT8 Register, UINT8 *Data, UINTN Size, BOOLEAN Read) {
  BOOLEAN Ok = StartBus () && WriteByte (0x90) && WriteByte (Register);
  if (Read && Ok) {
    Ok = StartBus () && WriteByte (0x91);
  }
  for (UINTN Index = 0; Ok && Index < Size; Index++) {
    Ok = Read ? ReadByte (&Data[Index], Index + 1 == Size) : WriteByte (Data[Index]);
  }
  DriveLine (Sda, FALSE);
  Ok = ReleaseClock () && Ok;
  DriveLine (Sda, TRUE);
  return Ok;
}

EFI_STATUS EFIAPI In2010PrepareTouch (IN IN2010_ENABLE_TOUCH_POWER EnablePower) {
  UINT8 Event[8];
  UINT8 Id[3];
  UINT8 Functions[] = { 1, 0 };
  EFI_STATUS Status;

  if (EnablePower == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  MmioWrite32 (PinBase (Reset) + InputOutput, 0);
  MmioWrite32 (PinBase (Reset), 3 | (3 << 6) | OutputEnable);
  Status = EnablePower ();
  if (EFI_ERROR (Status)) {
    return Status;
  }
  DriveLine (Sda, TRUE);
  DriveLine (Scl, TRUE);
  MmioWrite32 (PinBase (Irq), 0);
  MmioWrite32 (PinBase (Reset) + InputOutput, OutputHigh);
  MicroSecondDelay (140000);
  for (UINTN Attempt = 0; Attempt < 50; Attempt++) {
    if (Transfer (0x60, Event, sizeof (Event), TRUE)) {
      UINT8 Kind = (Event[0] >> 2) & 15;
      if ((Event[0] & 3) == 1 && (Kind == 2 || Kind == 7) && Event[1] == 0) {
        break;
      }
    }
    MicroSecondDelay (20000);
  }
  if (!Transfer (0x52, Id, sizeof (Id), TRUE) ||
      Id[0] != 0xAC || Id[1] != 0x37 || Id[2] != 0x71) {
    return EFI_NO_RESPONSE;
  }
  if (!Transfer (0x30, Functions, sizeof (Functions), FALSE) ||
      !Transfer (0x10, NULL, 0, FALSE)) {
    return EFI_DEVICE_ERROR;
  }
  return EFI_SUCCESS;
}
