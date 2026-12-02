// SPDX-License-Identifier: MIT
#ifndef INSTANTNOODLE_SY771_HANDOFF_LIB_H_
#define INSTANTNOODLE_SY771_HANDOFF_LIB_H_
#include <Uefi.h>

// Called with reset asserted. The board must enable and retain both rails.
typedef EFI_STATUS (EFIAPI *IN2010_ENABLE_TOUCH_POWER)(VOID);

// Call once during board initialization, before publishing the OTCH SSDT.
EFI_STATUS EFIAPI In2010PrepareTouch (IN IN2010_ENABLE_TOUCH_POWER EnablePower);
#endif
