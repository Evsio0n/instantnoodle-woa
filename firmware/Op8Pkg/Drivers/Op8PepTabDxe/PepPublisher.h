/* SPDX-License-Identifier: MIT
 *  Caller supplies its existing reserved PRLG page.
 * Do not install a second PEP0 or a static M1OW. */
#pragma once
#include <Uefi.h>
BOOLEAN Op8PowerTableInstalled(VOID);
EFI_STATUS Op8HoldFabric(EFI_BOOT_SERVICES *);
EFI_STATUS Op8InstallPepSmmu(EFI_BOOT_SERVICES *,EFI_PHYSICAL_ADDRESS,UINTN,UINTN *);
EFI_STATUS HoldGpuPowerForWindows(EFI_BOOT_SERVICES *);
