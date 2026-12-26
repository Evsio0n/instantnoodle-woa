/* SPDX-License-Identifier: MIT */
/*
 * op8pep: platform extension plug-in (PEP) for Windows on the OnePlus 8 (Qualcomm SM8250).
 *
 * This header holds what every source file needs. x.h declares what x.c offers the
 * others; the comment at the top of the .c file explains how it works.
 *
 * "qcpep" below is Qualcomm's PEP driver for a related chip. op8pep answers the same drivers (qcdx for the GPU and
 * display, qcsmmu for the SMMUs), so where its behaviour had to match, the comment says so.
 */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <pepfx.h>
#include <acpiioct.h>
#include "resources.h"
#include "demand.h"
#include "report/thermal_packet.h"
#include "power_gate.h"
#include "display/display.h"

#define OP8PEP_TAG 'pp8O'

#define OP8_OWN_DEVICES    3  /* \_SB.GPU0, \_SB.MMU0, \_SB.MMU1 */
#define OP8_MAX_COMPONENTS 16 /* per device; GPU0 has the most, 12 */
