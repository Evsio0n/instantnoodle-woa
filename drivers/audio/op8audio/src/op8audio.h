/* SPDX-License-Identifier: MIT */
/* op8audio.h -- constants and types of op8audio.cpp */
#pragma once
#include <portcls.h>
#include <ksmedia.h>
#include "common/audio_shared.h"

#define TAG 'oA8P'

/* One stream per direction. Keep a timed-out mapping and its port alive
   across stream destruction until the worker gives up the buffer. */
struct ENDPOINT {
    OP8_AUDIO_SHARED Shared;
    volatile LONG Open;
    PPORTWAVERTSTREAM HeldPort;
    PMDL HeldMdl;
    PUCHAR HeldVa;

    BOOLEAN Reclaim()
    {
        if (InterlockedCompareExchange(&Shared.Streaming, 0, 0))
            return FALSE;
        if (HeldPort) {
            Shared.Ring = NULL;
            Shared.RingBytes = 0;
            HeldPort->UnmapAllocatedPages(HeldVa, HeldMdl);
            HeldPort->FreePagesFromMdl(HeldMdl);
            HeldPort->Release();
            HeldPort = NULL;
            HeldMdl = NULL;
            HeldVa = NULL;
        }
        return TRUE;
    }
};

/* ---- a small IUnknown base ---- */
#define REFCOUNT_IMPL                                                           \
    LONG Ref = 1;                                                               \
    STDMETHODIMP_(ULONG) AddRef() { return (ULONG)InterlockedIncrement(&Ref); } \
    STDMETHODIMP_(ULONG) Release()                                              \
    {                                                                           \
        LONG r = InterlockedDecrement(&Ref);                                    \
        if (!r)                                                                 \
            delete this;                                                        \
        return (ULONG)r;                                                        \
    }
