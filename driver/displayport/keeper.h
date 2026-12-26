/* SPDX-License-Identifier: MIT */
/* keeper.h -- the thread that keeps the external display running */
#pragma once
#include "op8dp.h"

NTSTATUS KeeperStart(VOID);
VOID KeeperStop(VOID);
VOID GuardPanel(VOID);  /* the phone's panel: its tear check words put back when they were changed */
VOID MatchOutput(VOID); /* the external picture: the pixel block as the display driver meant it */
