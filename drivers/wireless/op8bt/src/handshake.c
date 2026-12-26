/* SPDX-License-Identifier: MIT */
/* No HCI commands or UART access. Copy state under the transport lock and
   write Op8HciStartup and Op8BtPollV1 after releasing it. */
#include "handshake.h"

void SnapshotTransport(WDFDEVICE device)
{
    RADIO *r = GetRadio(device);
    ULONG values[20] = {2};
    WdfWaitLockAcquire(r->lock, NULL);
    for (ULONG i = 0; i < 5; ++i)
        values[i + 1] = r->calls[i];
    values[6] = r->commands;
    values[7] = r->events;
    values[8] = r->aclTx;
    values[9] = r->aclRx;
    values[10] = r->parseErrors;
    values[11] = r->lastControl;
    values[12] = r->lastStatus;
    values[13] = r->lastOp;
    values[14] = r->lastEventOp;
    values[15] = r->lastHciStatus;
    values[16] = r->denied;
    values[17] = r->delivered;
    values[18] = r->sawGetCaps;
    values[19] = r->firstFailure;
    /* Save HCI state on change. Rate-limit only the poll counters to once per minute. */
    BOOLEAN changed = RtlCompareMemory(values, r->lastSnap, sizeof(values)) != sizeof(values);
    if (changed)
        RtlCopyMemory(r->lastSnap, values, sizeof(values));
    ULONGLONG now = KeQueryInterruptTime();
    BOOLEAN stats = now >= r->nextStats;
    ULONG poll[10];
    if (stats) {
        r->nextStats = now + 600000000ULL;
        RtlCopyMemory(poll, r->pollStats, sizeof(poll));
        poll[0] = 1;
        poll[7] = r->ctrlSleeping;
        poll[8] = r->quietPolls;
        poll[9] = IDLE_POLL_MS;
    }
    WdfWaitLockRelease(r->lock);
    if (!changed && !stats)
        return;
    WDFKEY key;
    if (!NT_SUCCESS(
            WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    DECLARE_CONST_UNICODE_STRING(name, L"Op8HciStartup");
    if (changed)
        WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(values), values);
    DECLARE_CONST_UNICODE_STRING(pollName, L"Op8BtPollV1");
    if (stats)
        WdfRegistryAssignValue(key, &pollName, REG_BINARY, sizeof(poll), poll);
    WdfRegistryClose(key);
}
