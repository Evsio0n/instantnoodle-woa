/* SPDX-License-Identifier: MIT */
/*
 * Only the driver that arms the APSS watchdog disables it. Other drivers can pet it
 * but cannot extend the owner's window. A new owner sets a 31 s timeout.
 *
 * Each driver pets every 5 s for up to 12 minutes, skipping pets while its work item
 * has been pending for at least 30 s. A blocked write to LogPath stalls pets too.
 * Put receives the counters and exit reason (WdWhy 1 for expiry, 2 for stop).
 */
#include "watchdog.h"

#include <ntstrsafe.h>

/* Put is optional (op8pil keeps no status values). */
static VOID WdPut(OP8_WD *wd, PCWSTR name, ULONG v)
{
    if (wd->Put)
        wd->Put(name, v);
}

#define OP8_WD_TICKS    (31u * 32768u) /* 0xF8000: 31 s of the 32768 Hz sleep clock (Wdog.c's units) */
#define OP8_WD_PET_MS   5000u
#define OP8_WD_LIMIT_MS (12u * 60u * 1000u)
#define OP8_WD_STALE_MS 30000u

NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout);

ULONG Op8WdRd(OP8_WD *wd, ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(wd->Wdt + off)); }

VOID Op8WdWr(OP8_WD *wd, ULONG off, ULONG v)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(wd->Wdt + off), v);
    KeMemoryBarrier();
}

/* one line into the beat log (only on the watchdog thread: wd->Log is its handle) */
VOID Op8WdLine(OP8_WD *wd, PCSTR fmt, ...)
{
    CHAR line[768];
    va_list a;
    size_t left = 0;
    IO_STATUS_BLOCK io;
    va_start(a, fmt);
    RtlStringCbVPrintfExA(line, sizeof(line), NULL, &left, 0, fmt, a);
    va_end(a);
    if (wd->Log)
        ZwWriteFile(wd->Log, NULL, NULL, NULL, &io, line, (ULONG)(sizeof(line) - left), NULL, NULL);
}

/* A pending item measures how long the system worker queue has gone without servicing us. */
static VOID Op8WdWork(PVOID ioObject, PVOID ctx, PIO_WORKITEM item)
{
    OP8_WD *wd = (OP8_WD *)ctx;
    UNREFERENCED_PARAMETER(ioObject);
    UNREFERENCED_PARAMETER(item);
    InterlockedIncrement(&wd->ItemRuns);
    InterlockedExchange(&wd->ItemBusy, 0);
}

static VOID Op8WdLoop(PVOID ctx)
{
    OP8_WD *wd = (OP8_WD *)ctx;
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    CHAR text[512];
    ULONG start = wd->Ms(), beat = 0, pets = 0, stale = 0, queuedAt = 0, why = 0;
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    RtlInitUnicodeString(&n, wd->LogPath);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&wd->Log, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                                 FILE_SHARE_READ, FILE_OVERWRITE_IF,
                                 FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0)))
        wd->Log = NULL;
    if (wd->Owner == OP8_WD_OWNER)
        Op8WdLine(
            wd,
            "[%6lu ms] wd: armed, bite after 31 s without a pet; pets every %lu ms for %lu ms; liveness: DelayedWorkQueue item within %lu ms\n",
            start, OP8_WD_PET_MS, OP8_WD_LIMIT_MS, OP8_WD_STALE_MS);
    else
        Op8WdLine(
            wd,
            "[%6lu ms] wd: joined (the watchdog was enabled already: EN %#lx BITE %#lx); pets every %lu ms for %lu ms and leaves it on; "
            "liveness: DelayedWorkQueue item within %lu ms\n",
            start, Op8WdRd(wd, 0x08), Op8WdRd(wd, 0x14), OP8_WD_PET_MS, OP8_WD_LIMIT_MS, OP8_WD_STALE_MS);
    for (;;) {
        ULONG now = wd->Ms();
        BOOLEAN late = FALSE;
        if (now - start >= OP8_WD_LIMIT_MS) {
            why = 1;
            break;
        }
        if (*wd->Stop) {
            why = 2;
            break;
        }
        if (InterlockedCompareExchange(&wd->ItemBusy, 1, 0) == 0) {
            queuedAt = now;
            IoQueueWorkItemEx(wd->Item, Op8WdWork, DelayedWorkQueue, wd);
        } else
            late = now - queuedAt >= OP8_WD_STALE_MS;
        if (!late) {
            Op8WdWr(wd, 0x04, 1);
            pets++;
        } else
            stale++;
        text[0] = 0;
        if (wd->Beat)
            wd->Beat(wd, text, sizeof(text)); /* may write its own once-only lines first (Op8WdLine) */
        Op8WdLine(wd, "[%6lu ms] wd %lu: %s | %s | work items %ld | stage %lu err %#lx | wd EN %#lx\n", now, beat,
                  late ? "NO PET (worker item late)" : "pet", text, wd->ItemRuns, *wd->Stage, *wd->Err,
                  Op8WdRd(wd, 0x08));
        beat++;
        WdPut(wd, L"WdBeat", beat);
        WdPut(wd, L"WdSgfsr", wd->Sgfsr ? wd->Sgfsr() : 0);
        WdPut(wd, L"WdPets", pets);
        WdPut(wd, L"WdStale", stale);
        LARGE_INTEGER t;
        t.QuadPart = -(LONGLONG)OP8_WD_PET_MS * 10000;
        if (KeWaitForSingleObject(&wd->Quit, Executive, KernelMode, FALSE, &t) == STATUS_SUCCESS) {
            why = 2;
            break;
        }
    }
    if (wd->Owner == OP8_WD_OWNER) {
        Op8WdWr(wd, 0x08, 0); /* watchdog off: only the driver that armed it */
        __asm__ volatile("dsb sy" ::: "memory");
        Op8WdLine(wd, "[%6lu ms] wd: watchdog OFF (%s) after %lu beats, %lu pets, %lu left out; EN reads %#lx\n",
                  wd->Ms(), why == 1 ? "12 minutes over" : "driver unload", beat, pets, stale, Op8WdRd(wd, 0x08));
    } else {
        Op8WdLine(
            wd,
            "[%6lu ms] wd: petting ended (%s) after %lu beats, %lu pets, %lu left out; watchdog left as it is (the driver "
            "that armed it turns it off); EN reads %#lx\n",
            wd->Ms(), why == 1 ? "12 minutes over" : "driver unload", beat, pets, stale, Op8WdRd(wd, 0x08));
    }
    WdPut(wd, L"WdWhy", why);
    WdPut(wd, L"WdOffMs", wd->Ms());
    WdPut(wd, L"WdArmed", 0);
    if (wd->Log) {
        ZwClose(wd->Log);
        wd->Log = NULL;
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* Set the KPSS watchdog timeouts only when WDT_EN bit 0 is clear. See firmware/Op8Pkg/Drivers/Op8El2Dxe/Wdog.c. */
BOOLEAN Op8WdStart(OP8_WD *wd)
{
    UNICODE_STRING gn;
    HANDLE gh = NULL;
    PKEVENT gate;
    BOOLEAN held = FALSE, ok = FALSE;
    PHYSICAL_ADDRESS pa;
    if (!wd->Driver || !(wd->Item = ExAllocatePool2(POOL_FLAG_NON_PAGED, IoSizeofWorkItem(), wd->Tag))) {
        wd->Say("[%6lu ms] wd: no work item\n", wd->Ms());
        return FALSE;
    }
    IoInitializeWorkItem(wd->Driver, wd->Item);
    pa.QuadPart = (LONGLONG)OP8_WD_PHYS;
    if (!(wd->Wdt = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE))) {
        wd->Say("[%6lu ms] wd: map %#llx failed\n", wd->Ms(), OP8_WD_PHYS);
        return FALSE;
    }
    /* Serialize the enable check and arm/join across drivers. */
    RtlInitUnicodeString(&gn, L"\\BaseNamedObjects\\OP8ApssWdV1");
    gate = IoCreateSynchronizationEvent(&gn, &gh);
    if (gate) {
        LARGE_INTEGER limit;
        limit.QuadPart = -5LL * 10000000LL;
        held = KeWaitForSingleObject(gate, Executive, KernelMode, FALSE, &limit) == STATUS_SUCCESS;
    }
    if (!held) {
        wd->Say("[%6lu ms] wd: arm/join event %s: watchdog start skipped\n", wd->Ms(),
                gate ? "not acquired in 5 s" : "unavailable");
        if (gh)
            ZwClose(gh);
        MmUnmapIoSpace((PVOID)wd->Wdt, 0x1000);
        wd->Wdt = NULL;
        IoUninitializeWorkItem(wd->Item);
        ExFreePoolWithTag(wd->Item, wd->Tag);
        wd->Item = NULL;
        return FALSE;
    }
    wd->Say("[%6lu ms] wd: APSS watchdog before: EN %#lx STS %#lx BARK %#lx BITE %#lx\n", wd->Ms(), Op8WdRd(wd, 0x08),
            Op8WdRd(wd, 0x0c), Op8WdRd(wd, 0x10), Op8WdRd(wd, 0x14));
    if (Op8WdRd(wd, 0x08) & 1) {
        /* Pet the running watchdog without changing its timeouts. */
        wd->Owner = OP8_WD_JOINED;
        Op8WdWr(wd, 0x04, 1);
        wd->Say(
            "[%6lu ms] wd: APSS watchdog already enabled: EN %#lx BARK %#lx BITE %#lx: joined (this driver pets it and leaves "
            "it on; the driver that armed it turns it off)\n",
            wd->Ms(), Op8WdRd(wd, 0x08), Op8WdRd(wd, 0x10), Op8WdRd(wd, 0x14));
        ok = TRUE;
    } else {
        Op8WdWr(wd, 0x08, 0); /* WDT_EN off */
        __asm__ volatile("dsb sy" ::: "memory");
        Op8WdWr(wd, 0x04, 1);            /* WDT_RST: count from 0 */
        Op8WdWr(wd, 0x10, OP8_WD_TICKS); /* WDT_BARK_TIME */
        Op8WdWr(wd, 0x14, OP8_WD_TICKS); /* WDT_BITE_TIME */
        __asm__ volatile("dsb sy" ::: "memory");
        Op8WdWr(wd, 0x08, 1); /* enable, bark interrupt masked */
        __asm__ volatile("dsb sy" ::: "memory");
        ULONG en = Op8WdRd(wd, 0x08), bite = Op8WdRd(wd, 0x14);
        wd->Say("[%6lu ms] wd: APSS watchdog armed: EN %#lx BARK %#lx BITE %#lx (want 1, %#x)\n", wd->Ms(), en,
                Op8WdRd(wd, 0x10), bite, OP8_WD_TICKS);
        if ((en & 3) != 1 || bite != OP8_WD_TICKS) {
            Op8WdWr(wd, 0x08, 0);
            wd->Say("[%6lu ms] wd: readback wrong: watchdog off again\n", wd->Ms());
        } else {
            wd->Owner = OP8_WD_OWNER;
            ok = TRUE;
        }
    }
    KeSetEvent(gate, IO_NO_INCREMENT, FALSE);
    if (gh)
        ZwClose(gh);
    if (!ok)
        return FALSE;
    KeInitializeEvent(&wd->Quit, NotificationEvent, FALSE);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS s = PsCreateSystemThread(&wd->Thread, THREAD_ALL_ACCESS, &oa, NULL, NULL, Op8WdLoop, wd);
    if (!NT_SUCCESS(s)) {
        wd->Thread = NULL;
        if (wd->Owner == OP8_WD_OWNER) {
            Op8WdWr(wd, 0x08, 0);
            wd->Say("[%6lu ms] wd: thread not created (%#lx): watchdog off again\n", wd->Ms(), (ULONG)s);
        } else
            wd->Say("[%6lu ms] wd: thread not created (%#lx): not petting (watchdog left as it is)\n", wd->Ms(),
                    (ULONG)s);
        wd->Owner = 0;
        return FALSE;
    }
    WdPut(wd, L"WdArmed", 1);
    WdPut(wd, L"WdOwner", wd->Owner);
    return TRUE;
}

/* Join the thread. The mapping and work item remain with the caller. */
VOID Op8WdStop(OP8_WD *wd)
{
    if (wd->Thread) {
        KeSetEvent(&wd->Quit, IO_NO_INCREMENT, FALSE);
        ZwWaitForSingleObject(wd->Thread, FALSE, NULL);
        ZwClose(wd->Thread);
        wd->Thread = NULL;
    }
}
