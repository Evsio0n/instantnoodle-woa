/* SPDX-License-Identifier: MIT */
/*
 * op8netcx.h -- The part of op8net.c that op8mbb.c calls with
 * NetAdapterCx's own types (include <netadaptercx.h> first); op8mdm.c needs only op8net.h.
 */
#pragma once
#include "op8net.h"

/* From the class extension's "create an adapter" callback: the adapter object made from `init`; then, once the class
   extension has taken it, its capabilities set and the adapter started. One adapter at a time. */
NTSTATUS Op8NetAdapterCreate(struct op8net *net, NETADAPTER_INIT *init, NETADAPTER *adapter);
NTSTATUS Op8NetAdapterStart(struct op8net *net, NETADAPTER adapter);
