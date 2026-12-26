/* SPDX-License-Identifier: MIT */
/*
 * Status thread. Saves the status every 15 s for the first 5 minutes, every 60 s until 30 minutes, and after that only
 * the sleep record once a minute (standby is measured hours after boot). It also logs when the SMMU and PEP device
 * interfaces come and go, because the GPU start depends on that order. Observation only: no device is opened.
 */
#include "op8pep.h"
#include "PEP_Utilities.h"
#include "PEP_Feature.h"
#include "PEP_Driver.h"
#include "PEP_Links.h"
#include "PEP_Monitor.h"
#include "PEP_SleepStats.h"
#include <initguid.h>
#include <wdmguid.h>

OP8_SMMU_PROBES g_Op8Smmu;
/* Interface classes of the two SMMUs, as the GPU and display client tables in the DSDT name them. */
static const GUID g_Op8SmmuGuid[2] = {
    { 0x36079ae4, 0x78e8, 0x452d, { 0xaf, 0x50, 0x0c, 0xff, 0x78, 0xb2, 0xf1, 0xca } }, /* MMU0 (apps SMMU) */
    { 0x9833c712, 0x3292, 0x4ffb, { 0xb0, 0xf4, 0x2b, 0xd2, 0x0e, 0x1f, 0x7f, 0x66 } }, /* MMU1 (GPU SMMU) */
};

static const GUID Op8PrivateClass = { 0xc7dda6af, 0xf449, 0x4b19, { 0x90, 0x3e, 0xce, 0x97, 0xb8, 0xb7, 0xab, 0xc8 } };

static const GUID *const g_Classes[] = { &g_Op8SmmuGuid[0], &g_Op8SmmuGuid[1], &Op8PepInterface, &Op8PrivateClass };
static PVOID g_Watches[RTL_NUMBER_OF(g_Classes)];

static DRIVER_NOTIFICATION_CALLBACK_ROUTINE Op8InterfaceChange;

static NTSTATUS Op8InterfaceChange(PVOID Notification, PVOID Context)
{
    const DEVICE_INTERFACE_CHANGE_NOTIFICATION *event = Notification;
    ULONG code;
    if (RtlEqualMemory(&event->Event, &GUID_DEVICE_INTERFACE_ARRIVAL, sizeof(GUID)))
        code = OP8EV_INTERFACE_ARRIVAL;
    else if (RtlEqualMemory(&event->Event, &GUID_DEVICE_INTERFACE_REMOVAL, sizeof(GUID)))
        code = OP8EV_INTERFACE_REMOVAL;
    else
        return STATUS_SUCCESS;
    Op8Log(code, STATUS_SUCCESS, (ULONG_PTR)Context, KeQueryInterruptTime() / 10000);
    return STATUS_SUCCESS;
}

static VOID Op8WatchInterfaces(VOID)
{
    ULONG k;
    for (k = 0; k < RTL_NUMBER_OF(g_Classes); ++k) {
        NTSTATUS status = IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
                                                         PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
                                                         (PVOID)g_Classes[k], WdfDriverWdmGetDriverObject(g_Driver),
                                                         Op8InterfaceChange, (PVOID)(ULONG_PTR)k, &g_Watches[k]);
        Op8Log(OP8EV_INTERFACE_WATCH, status, k, KeQueryInterruptTime() / 10000);
    }
}

/* Clients use the first link, active or not. 0 = no link, 1 = the first link is active, 2 = it is not, 3 = only the
 * active list has links. The two lists are read one after the other and may disagree while PnP is busy. */
static ULONG Op8FirstLinkState(PCWSTR all, PCWSTR active, PULONG count)
{
    UNICODE_STRING first, current;
    ULONG match = 0;
    *count = 0;
    if (all && *all)
        RtlInitUnicodeString(&first, all);
    else
        RtlInitUnicodeString(&first, NULL);
    while (active && *active) {
        RtlInitUnicodeString(&current, active);
        if (first.Length && RtlEqualUnicodeString(&first, &current, TRUE))
            match = 1;
        ++*count;
        while (*active)
            ++active;
        ++active;
    }
    if (!first.Length)
        return *count ? 3 : 0;
    return match ? 1 : 2;
}

static VOID Op8ObservePepOrder(PCWSTR all, ULONG total, NTSTATUS status)
{
    PWSTR active = NULL;
    ULONG count = 0, state = 4;
    if (NT_SUCCESS(status)) {
        status = IoGetDeviceInterfaces(&Op8PepInterface, NULL, 0, &active);
        if (NT_SUCCESS(status))
            state = Op8FirstLinkState(all, active, &count);
    }
    if (active)
        ExFreePool(active);
    Op8Log(OP8EV_PEP_ORDER, status, ((ULONG64)total << 32) | count, state);
}

static VOID Op8ListInterfaces(VOID)
{
    ULONG k;
    for (k = 0; k < RTL_NUMBER_OF(g_Classes); ++k) {
        PWSTR list = NULL;
        ULONG count = 0;
        NTSTATUS status = IoGetDeviceInterfaces(g_Classes[k], NULL, DEVICE_INTERFACE_INCLUDE_NONACTIVE, &list);
        if (NT_SUCCESS(status) && list) {
            PWSTR cursor = list;
            while (*cursor) {
                ++count;
                while (*cursor)
                    ++cursor;
                ++cursor;
            }
        }
        if (g_Classes[k] == &Op8PepInterface)
            Op8ObservePepOrder(list, count, status);
        if (list)
            ExFreePool(list);
        Op8Log(OP8EV_INTERFACE_LIST, status, k, count);
    }
}

/* Records whether the SMMU interfaces are present. */
VOID Op8ProbeSmmu(VOID)
{
    LONG n = g_Op8Smmu.Count;
    OP8_SMMU_PROBE *p;
    ULONG k;
    if (n < 0 || n >= OP8_SMMU_MAX || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    p = &g_Op8Smmu.Probe[n];
    p->Ms = (ULONG)(KeQueryInterruptTime() / 10000);
    for (k = 0; k < 2; ++k) {
        PWSTR list = NULL;
        NTSTATUS st = IoGetDeviceInterfaces(&g_Op8SmmuGuid[k], NULL, 0, &list);
        p->ListStatus[k] = st;
        p->Links[k] = 0;
        p->OpenStatus[k] = OP8_SMMU_NOT_TRIED;
        if (NT_SUCCESS(st) && list != NULL) {
            PWSTR s = list;
            while (*s != L'\0') { /* MULTI_SZ: count the links */
                p->Links[k]++;
                while (*s != L'\0')
                    ++s;
                ++s;
            }
            if (list[0] != L'\0') {
                ULONG c;
                if (g_Op8Smmu.Link[k][0] == L'\0') {
                    for (c = 0; c + 1 < RTL_NUMBER_OF(g_Op8Smmu.Link[k]) && list[c] != L'\0'; ++c)
                        g_Op8Smmu.Link[k][c] = list[c];
                    g_Op8Smmu.Link[k][c] = L'\0';
                }
            }
        }
        if (list != NULL)
            ExFreePool(list);
    }
    g_Op8Smmu.Count = n + 1;
    Op8Log(OP8EV_SMMU_PROBE, p->OpenStatus[0], ((ULONG64)p->Links[0] << 32) | p->Links[1],
           (ULONG64)(ULONG)p->OpenStatus[1]);
}

VOID Op8MonitorThread(PVOID Context)
{
    LARGE_INTEGER t;
    ULONG i;
    UNREFERENCED_PARAMETER(Context);
    Op8WatchInterfaces();
    Op8ListInterfaces();
    for (i = 0; i < 20 + 25; ++i) {
        t.QuadPart = (i < 20 ? -15LL : -60LL) * 10000000;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
        Op8ProbeSmmu();
        Op8ListInterfaces();
        Op8SaveStatus(g_Driver);
    }
    for (i = 0; i < RTL_NUMBER_OF(g_Watches); ++i) {
        if (g_Watches[i])
            IoUnregisterPlugPlayNotificationEx(g_Watches[i]);
    }

    for (;;) {
        t.QuadPart = -60LL * 10000000;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
        Op8SleepSave(g_Driver);
    }
}
