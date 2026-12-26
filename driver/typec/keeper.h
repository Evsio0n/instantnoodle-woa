/* SPDX-License-Identifier: MIT */
/* keeper.h -- stop joins the thread before the FSA and SPMI mappings are released */
#pragma once
#include "op8pd.h"

NTSTATUS KeeperStart(VOID);
VOID KeeperStop(VOID);
