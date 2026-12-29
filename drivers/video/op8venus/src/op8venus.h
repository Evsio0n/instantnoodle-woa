/* SPDX-License-Identifier: GPL-2.0-only */
/* op8venus.h -- requests to the decoder thread and the saved result */
#pragma once
#include "venus.h"

/* Only the powered VCM build has a PEP client. */
#ifdef OP8_VCM_RATE_V2
BOOLEAN Op8RateNext(CTX *c);
void Op8PublishClock(const ULONG *words,ULONG bytes);
#endif
SRV_REQ *SrvNext(CTX *c); /* wait for the next request; NULL = the decoder is being closed */
void SrvDone(CTX *c, SRV_REQ *q, NTSTATUS status);
void SetResultProgress(VD4_RESULT *r, ULONG stage, BOOLEAN flush);
