/* SPDX-License-Identifier: MIT */
/* op8gnss_internal.h -- constants and types of op8gnss.c */
#pragma once
#include <ntddk.h>
#include <windef.h>
#include <wdf.h>
#include <gnssdriver.h>
#include "op8gnss.h"

#define SESSIONS 4u

struct session {
    ULONG id; /* the location service's number for it */
    GNSS_FIXSESSIONTYPE type;
    ULONG interval;     /* ms */
    ULONG serial;       /* the last place it was given */
    WDFFILEOBJECT file; /* who started it; NULL: the slot is free */
    BOOLEAN done;       /* a single fix, and it was given */
};

struct op8gnss {
    KSPIN_LOCK lock; /* the sessions, the last place */
    PKEVENT wake;
    struct session session[SESSIONS];
    struct mdm_fix fix;             /* wiped when no session is left */
    WDFQUEUE fixes;                 /* requests that wait for a place */
    WDFQUEUE hold;                  /* those of them looked at already, while the others are */
    WDFQUEUE listeners;             /* requests that wait for an event this receiver does not have */
    struct op8gnss_refused refused; /* the last request refused, for the log */
    BOOLEAN refused_new;
};

typedef struct {
    struct op8gnss *g;
} CHILD;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CHILD, Child)
