/* SPDX-License-Identifier: MIT */
/* driver.h -- shared state of driver.c */
#pragma once
#include "op8pep.h"

extern WDFDRIVER g_Driver;
extern PVOID volatile g_Op8PublishedDevice; /* the device once its PEP interface is enabled, else NULL */
