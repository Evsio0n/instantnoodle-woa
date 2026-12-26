/* SPDX-License-Identifier: MIT */
/* PEP_Driver.h -- shared state of PEP_Driver.c */
#pragma once
#include "op8pep.h"

extern WDFDRIVER g_Driver;
extern PVOID volatile g_Op8PublishedDevice; /* the device once its PEP interface is enabled, else NULL */
