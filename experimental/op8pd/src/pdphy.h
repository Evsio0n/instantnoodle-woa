/* SPDX-License-Identifier: MIT */
/* pdphy.h -- source messages and reset indication */
#pragma once
#include "op8pd.h"

extern LONG Pd;
extern volatile BOOLEAN GotHardReset;
VOID PdStart(VOID);
VOID PdStop(VOID);
VOID VconnOff(VOID);
BOOLEAN PdSend(USHORT type, ULONG nobj, const ULONG *obj, ULONG *ms);
BOOLEAN PdReceive(USHORT *hdr, ULONG *obj, ULONG *frame);
BOOLEAN PdWait(ULONG ms, USHORT *hdr, ULONG *obj);
BOOLEAN PdVdm(ULONG svid, ULONG cmd, ULONG pos, const ULONG *extra, ULONG nextra, ULONG *reply, ULONG *nreply);
VOID LogMessage(PCSTR dir, USHORT hdr, const ULONG *obj);
VOID LogDpStatus(PCSTR what, ULONG v);
