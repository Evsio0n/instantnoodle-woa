/* SPDX-License-Identifier: MIT */
/*
 * op8mbb.h -- the device as Windows' cellular interface.
 * op8mbb.c is the side of Windows' mobile-broadband class extension (MbbCx): Windows' MBIM control messages in and
 * out, and the adapter it asks for. op8mdm.c owns the device and the modem's thread; ../src/mdm_mbim.c answers.
 */
#pragma once

struct op8net;
struct op8mbb;
struct op8mbb_counts {
    ULONG in, out;            /* messages from Windows, messages Windows fetched */
    ULONG refused;            /* messages from Windows while the modem's thread was not there */
    ULONG in_lost, out_lost;  /* messages that did not fit the queues */
    ULONG empty;              /* fetches that found nothing */
    ULONG asked;              /* times Windows asked for an adapter */
    ULONG adapter;            /* of the adapter Windows asked for (the first time, or the time it worked): 0 made and started,
                                 else the NTSTATUS; ~0 none asked */
};

/* In EvtDeviceAdd before WdfDeviceCreate (NetAdapterCx and MbbCx take the device), then after it: the two message
   queues, which go with the device object, and the class extension told our callbacks. `wake` is set when Windows
   sent a message. */
NTSTATUS Op8MbbDeviceInit(PWDFDEVICE_INIT init);
NTSTATUS Op8MbbCreate(WDFDEVICE dev, PKEVENT wake, struct op8net *net, struct op8mbb **mbb);
void Op8MbbFree(struct op8mbb *mbb);
/* In EvtDevicePrepareHardware: which MBIM the device speaks and how long a message may be. */
void Op8MbbPrepare(struct op8mbb *mbb);
/* The modem's thread is there to answer (D0Entry) or gone (its end): without it Windows' messages fail at once. */
void Op8MbbServe(struct op8mbb *mbb, BOOLEAN on);
/* The modem's thread: the next message fragment Windows sent (0: none); a whole message for Windows. */
ULONG Op8MbbTake(struct op8mbb *mbb, UCHAR *message, ULONG size);
void Op8MbbGive(struct op8mbb *mbb, const UCHAR *message, ULONG length);
void Op8MbbCounts(struct op8mbb *mbb, struct op8mbb_counts *out);
