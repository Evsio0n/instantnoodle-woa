/* SPDX-License-Identifier: MIT */
/* watchdog_client.h -- keeps the SoC watchdog fed when the firmware left it on */
#pragma once
#include "op8pep.h"

VOID Op8WdJoin(_In_ WDFDRIVER Driver);
