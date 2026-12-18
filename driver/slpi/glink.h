/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* The SLPI worker owns both rings and the GLINK protocol state. */
#pragma once
#include "xnu/slpi_glink_core.h"

extern struct sg_core Link;
extern ULONG LinkDesc, LinkTx, LinkTxSize, LinkRx, LinkRxSize;

ULONG ItemAny(USHORT want, ULONG *bytes);
BOOLEAN LinkMake(USHORT id, ULONG bytes);
int LinkEmit(void *ctx, const uint8_t *b, unsigned n);
void LinkNote(void *ctx, unsigned event, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
VOID LinkPeek(ULONG tail, UCHAR *out, ULONG n);
