/* SPDX-License-Identifier: MIT */
/* fsa.h -- the side-band pins of the plug */
#pragma once
#include "op8dp.h"

/* FsaSet: 0 the plug's side-band pins to USB, 1 to AUX (CC1), 2 to AUX (CC2); 0 = done */
ULONG FsaSet(ULONG what);
VOID FsaUnmap(VOID);
