/* SPDX-License-Identifier: MIT */
/* op8wd.h -- shared, header-only (Windows kernel drivers op8adsp and op8slpi, from iteration 38): the APSS watchdog as
   the automatic way out of a DSP release at EL2.  EL2 only: a driver calls Op8WdStart only on its EL2 path (the ACPI
   table QHE2 says our firmware owns EL2, CurrentEL 0x8); at EL1 the watchdog belongs to the hypervisor and nothing
   here runs.

   Written 2026-12-11 (iteration 38) by moving op8adsp's iteration-36 code (adsp.inc WdStart /
   WdLoop / WdWork / WdLine, and the watchdog part of Unload) here unchanged in what it does, so that op8slpi's EL2
   start (iteration 38) uses the same code.  What it does (op8adsp adsp.inc header "EL2 only: the APSS watchdog as the
   automatic way out of the ADSP release (iteration 36, 12-11)" has the history):
     - Op8WdStart maps the APSS watchdog (kpss layout at 0x17C10000: WDT_RST +0x04, WDT_EN +0x08, WDT_STS +0x0C,
       BARK_TIME +0x10, BITE_TIME +0x14), logs its registers, and
         * when WDT_EN bit 0 reads 0 (nobody armed it): arms it exactly as op8adsp did in iterations 36/37 and as
           Mu-Silicium Op8Pkg Op8El2Dxe/Wdog.c does at ExitBootServices: EN = 0, RST = 1 (count from 0), BARK_TIME =
           BITE_TIME = 31 s of the 32768 Hz sleep clock (0xF8000), EN = 1 without the bark interrupt (bit 1 clear),
           then reads EN and BITE back.  This driver is then the OWNER (Owner 1): only it turns the watchdog off, at
           the end of its window;
         * when WDT_EN bit 0 already reads 1 (the other DSP driver, or anyone else, armed it): changes nothing in the
           watchdog's set-up; this driver JOINS (Owner 2): it pets the watchdog like the owner does and never turns
           it off.
       Arm-or-join runs under the named synchronization event \BaseNamedObjects\OP8ApssWdV1 (at most 5 s wait; on a
       timeout it goes on without the event and says so), so two drivers that start at the same moment cannot both
       find EN 0 and both arm it.
     - then a system thread (Op8WdLoop) pets it (RST = 1) every 5 s for at most 12 minutes from Op8WdStart.  It leaves
       a pet out (and so lets the bite come after 31 s without pets from any driver) when a work item it queues on
       the system's DelayedWorkQueue has not run for 30 s: a system that still schedules this thread but no longer its
       worker threads is taken as hung.  Its beat-log line is written synchronously and through to disk, so a stuck
       file system stops its pets too.  With two drivers petting, a bite needs both to stop (both use the same
       liveness test, so a hung system stops both).
     - at the end of the window (or on Op8WdStop, the driver's unload): the OWNER writes EN = 0 (watchdog off) and
       logs "watchdog OFF"; a JOINED driver only stops petting and leaves EN as it is ("petting ended ... left on").
       If the owner's window ends first, the joined driver goes on petting a watchdog that is off (harmless writes of
       RST) until its own window ends.
   If Op8WdStart returns FALSE the watchdog is as it was (an arm whose readback is wrong is turned off again; a join
   changes nothing), and the caller must not release its DSP.
   The driver supplies its log (Say, Ms), its registry writer (Put), its stop flag and stage/error words, the beat-log
   path and a Beat callback that writes the driver's part of each beat line (SMMU fault registers, the DSP's SMP2P
   state; register READS only).  Registry values written through Put (REG_DWORD, the driver's service key):
     WdArmed (1 while this driver pets an enabled watchdog, 0 after), WdOwner (1 armed by this driver, 2 joined: it was
     already enabled), WdBeat, WdSgfsr (Sgfsr callback, 0 without one), WdPets, WdStale (beats with no pet because the
     liveness check failed), WdWhy (why petting ended: 1 its 12 minutes were over, 2 driver unload), WdOffMs (when).
   Beat-log lines (op8adsp's iteration-36 text; + " | wd EN <WDT_EN>" at the end of each beat line from iteration 38,
   so the log shows whether the shared watchdog is still on). */
#ifndef OP8_WD_H
#define OP8_WD_H

#define OP8_WD_PHYS         0x17C10000ULL
#define OP8_WD_TICKS        (31u * 32768u)          /* 0xF8000: 31 s of the 32768 Hz sleep clock (Wdog.c's units) */
#define OP8_WD_PET_MS       5000u
#define OP8_WD_LIMIT_MS     (12u * 60u * 1000u)
#define OP8_WD_STALE_MS     30000u
#define OP8_WD_OWNER        1u                      /* WdOwner: this driver armed the watchdog (and turns it off) */
#define OP8_WD_JOINED       2u                      /* WdOwner: it was enabled already; this driver only pets it */

/* the same declaration both drivers make for their unload (ntddk.h has none) */
NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout);

typedef struct _OP8_WD OP8_WD;
struct _OP8_WD {
    /* filled in by the driver before Op8WdStart */
    PDRIVER_OBJECT Driver;                          /* for the liveness work item (IoInitializeWorkItem) */
    PCWSTR LogPath;                                 /* beat log, e.g. L"\\??\\C:\\op8\\op8adsp-wd.log" */
    ULONG Tag;                                      /* pool tag of the work item */
    ULONG (*Ms)(VOID);                              /* the driver's milliseconds since its start */
    VOID (*Say)(PCSTR fmt, ...);                    /* the driver's log */
    VOID (*Put)(PCWSTR name, ULONG v);              /* REG_DWORD in the driver's service key */
    VOID (*Beat)(OP8_WD *wd, PCHAR text, size_t cb);   /* the driver's part of a beat line (reads only) */
    ULONG (*Sgfsr)(VOID);                           /* sGFSR for WdSgfsr (NULL: 0) */
    volatile LONG *Stop;                            /* the driver's stop flag (set in its unload) */
    ULONG *Stage, *Err;                             /* the driver's stage / error words for the beat line */
    /* state (Op8WdStart / Op8WdLoop) */
    volatile UCHAR *Wdt;
    ULONG Owner;                                    /* OP8_WD_OWNER or OP8_WD_JOINED once started, else 0 */
    HANDLE Thread, Log;
    KEVENT Quit;
    PIO_WORKITEM Item;
    volatile LONG ItemBusy, ItemRuns;
};

static __inline ULONG Op8WdRd(OP8_WD *wd, ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(wd->Wdt + off)); }
static __inline VOID Op8WdWr(OP8_WD *wd, ULONG off, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(wd->Wdt + off), v); KeMemoryBarrier(); }

/* one line into the beat log (only on the watchdog thread: wd->Log is its handle) */
static VOID Op8WdLine(OP8_WD *wd, PCSTR fmt, ...)
{
    CHAR line[768]; va_list a; size_t left = 0; IO_STATUS_BLOCK io;
    va_start(a, fmt); RtlStringCbVPrintfExA(line, sizeof(line), NULL, &left, 0, fmt, a); va_end(a);
    if (wd->Log) ZwWriteFile(wd->Log, NULL, NULL, NULL, &io, line, (ULONG)(sizeof(line) - left), NULL, NULL);
}

static VOID Op8WdWork(PVOID ioObject, PVOID ctx, PIO_WORKITEM item)
{
    OP8_WD *wd = (OP8_WD *)ctx;
    UNREFERENCED_PARAMETER(ioObject); UNREFERENCED_PARAMETER(item);
    InterlockedIncrement(&wd->ItemRuns);
    InterlockedExchange(&wd->ItemBusy, 0);
}

static VOID Op8WdLoop(PVOID ctx)
{
    OP8_WD *wd = (OP8_WD *)ctx;
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; CHAR text[512];
    ULONG start = wd->Ms(), beat = 0, pets = 0, stale = 0, queuedAt = 0, why = 0;
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    RtlInitUnicodeString(&n, wd->LogPath);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&wd->Log, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                 FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) wd->Log = NULL;
    if (wd->Owner == OP8_WD_OWNER)
        Op8WdLine(wd, "[%6lu ms] wd: armed, bite after 31 s without a pet; pets every %lu ms for %lu ms; liveness: DelayedWorkQueue item within %lu ms\n",
                  start, OP8_WD_PET_MS, OP8_WD_LIMIT_MS, OP8_WD_STALE_MS);
    else
        Op8WdLine(wd, "[%6lu ms] wd: joined (the watchdog was enabled already: EN %#lx BITE %#lx); pets every %lu ms for %lu ms and leaves it on; "
                  "liveness: DelayedWorkQueue item within %lu ms\n", start, Op8WdRd(wd, 0x08), Op8WdRd(wd, 0x14), OP8_WD_PET_MS,
                  OP8_WD_LIMIT_MS, OP8_WD_STALE_MS);
    for (;;) {
        ULONG now = wd->Ms(); BOOLEAN late = FALSE;
        if (now - start >= OP8_WD_LIMIT_MS) { why = 1; break; }
        if (*wd->Stop) { why = 2; break; }
        if (InterlockedCompareExchange(&wd->ItemBusy, 1, 0) == 0) { queuedAt = now; IoQueueWorkItemEx(wd->Item, Op8WdWork, DelayedWorkQueue, wd); }
        else late = now - queuedAt >= OP8_WD_STALE_MS;
        if (!late) { Op8WdWr(wd, 0x04, 1); pets++; } else stale++;
        text[0] = 0;
        if (wd->Beat) wd->Beat(wd, text, sizeof(text));   /* may write its own once-only lines first (Op8WdLine) */
        Op8WdLine(wd, "[%6lu ms] wd %lu: %s | %s | work items %ld | stage %lu err %#lx | wd EN %#lx\n", now, beat,
                  late ? "NO PET (worker item late)" : "pet", text, wd->ItemRuns, *wd->Stage, *wd->Err, Op8WdRd(wd, 0x08));
        beat++;
        wd->Put(L"WdBeat", beat); wd->Put(L"WdSgfsr", wd->Sgfsr ? wd->Sgfsr() : 0); wd->Put(L"WdPets", pets); wd->Put(L"WdStale", stale);
        LARGE_INTEGER t; t.QuadPart = -(LONGLONG)OP8_WD_PET_MS * 10000;
        if (KeWaitForSingleObject(&wd->Quit, Executive, KernelMode, FALSE, &t) == STATUS_SUCCESS) { why = 2; break; }
    }
    if (wd->Owner == OP8_WD_OWNER) {
        Op8WdWr(wd, 0x08, 0);   /* watchdog off: only the driver that armed it */
        __asm__ volatile("dsb sy" ::: "memory");
        Op8WdLine(wd, "[%6lu ms] wd: watchdog OFF (%s) after %lu beats, %lu pets, %lu left out; EN reads %#lx\n", wd->Ms(),
                  why == 1 ? "12 minutes over" : "driver unload", beat, pets, stale, Op8WdRd(wd, 0x08));
    } else {
        Op8WdLine(wd, "[%6lu ms] wd: petting ended (%s) after %lu beats, %lu pets, %lu left out; watchdog left as it is (the driver "
                  "that armed it turns it off); EN reads %#lx\n", wd->Ms(), why == 1 ? "12 minutes over" : "driver unload", beat, pets,
                  stale, Op8WdRd(wd, 0x08));
    }
    wd->Put(L"WdWhy", why); wd->Put(L"WdOffMs", wd->Ms()); wd->Put(L"WdArmed", 0);
    if (wd->Log) { ZwClose(wd->Log); wd->Log = NULL; }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* arm (or join) the watchdog and start its thread; FALSE = this driver does not pet it (and must not release its DSP) */
static BOOLEAN Op8WdStart(OP8_WD *wd)
{
    UNICODE_STRING gn; HANDLE gh = NULL; PKEVENT gate; BOOLEAN held = FALSE, ok = FALSE;
    PHYSICAL_ADDRESS pa;
    if (!wd->Driver || !(wd->Item = ExAllocatePool2(POOL_FLAG_NON_PAGED, IoSizeofWorkItem(), wd->Tag))) { wd->Say("[%6lu ms] wd: no work item\n", wd->Ms()); return FALSE; }
    IoInitializeWorkItem(wd->Driver, wd->Item);
    pa.QuadPart = (LONGLONG)OP8_WD_PHYS;
    if (!(wd->Wdt = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE))) { wd->Say("[%6lu ms] wd: map %#llx failed\n", wd->Ms(), OP8_WD_PHYS); return FALSE; }
    /* iteration 38: arm-or-join under one named event shared by the DSP drivers */
    RtlInitUnicodeString(&gn, L"\\BaseNamedObjects\\OP8ApssWdV1");
    gate = IoCreateSynchronizationEvent(&gn, &gh);
    if (gate) {
        LARGE_INTEGER limit; limit.QuadPart = -5LL * 10000000LL;
        held = KeWaitForSingleObject(gate, Executive, KernelMode, FALSE, &limit) == STATUS_SUCCESS;
    }
    if (!held) wd->Say("[%6lu ms] wd: arm/join event %s: going on without it\n", wd->Ms(), gate ? "not acquired in 5 s" : "unavailable");
    wd->Say("[%6lu ms] wd: APSS watchdog before: EN %#lx STS %#lx BARK %#lx BITE %#lx\n", wd->Ms(), Op8WdRd(wd, 0x08), Op8WdRd(wd, 0x0c),
            Op8WdRd(wd, 0x10), Op8WdRd(wd, 0x14));
    if (Op8WdRd(wd, 0x08) & 1) {
        /* iteration 38: enabled already (the other DSP driver armed it): join, change nothing in its set-up */
        wd->Owner = OP8_WD_JOINED;
        Op8WdWr(wd, 0x04, 1);   /* a pet, as every beat does */
        wd->Say("[%6lu ms] wd: APSS watchdog already enabled: EN %#lx BARK %#lx BITE %#lx: joined (this driver pets it and leaves "
                "it on; the driver that armed it turns it off)\n", wd->Ms(), Op8WdRd(wd, 0x08), Op8WdRd(wd, 0x10), Op8WdRd(wd, 0x14));
        ok = TRUE;
    } else {
        Op8WdWr(wd, 0x08, 0);                     /* WDT_EN off */
        __asm__ volatile("dsb sy" ::: "memory");
        Op8WdWr(wd, 0x04, 1);                     /* WDT_RST: count from 0 */
        Op8WdWr(wd, 0x10, OP8_WD_TICKS);          /* WDT_BARK_TIME */
        Op8WdWr(wd, 0x14, OP8_WD_TICKS);          /* WDT_BITE_TIME */
        __asm__ volatile("dsb sy" ::: "memory");
        Op8WdWr(wd, 0x08, 1);                     /* enable, bark interrupt masked */
        __asm__ volatile("dsb sy" ::: "memory");
        ULONG en = Op8WdRd(wd, 0x08), bite = Op8WdRd(wd, 0x14);
        wd->Say("[%6lu ms] wd: APSS watchdog armed: EN %#lx BARK %#lx BITE %#lx (want 1, %#x)\n", wd->Ms(), en, Op8WdRd(wd, 0x10), bite, OP8_WD_TICKS);
        if ((en & 3) != 1 || bite != OP8_WD_TICKS) { Op8WdWr(wd, 0x08, 0); wd->Say("[%6lu ms] wd: readback wrong: watchdog off again\n", wd->Ms()); }
        else { wd->Owner = OP8_WD_OWNER; ok = TRUE; }
    }
    if (held) KeSetEvent(gate, IO_NO_INCREMENT, FALSE);
    if (gh) ZwClose(gh);
    if (!ok) return FALSE;
    KeInitializeEvent(&wd->Quit, NotificationEvent, FALSE);
    OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS s = PsCreateSystemThread(&wd->Thread, THREAD_ALL_ACCESS, &oa, NULL, NULL, Op8WdLoop, wd);
    if (!NT_SUCCESS(s)) {
        wd->Thread = NULL;
        if (wd->Owner == OP8_WD_OWNER) { Op8WdWr(wd, 0x08, 0); wd->Say("[%6lu ms] wd: thread not created (%#lx): watchdog off again\n", wd->Ms(), (ULONG)s); }
        else wd->Say("[%6lu ms] wd: thread not created (%#lx): not petting (watchdog left as it is)\n", wd->Ms(), (ULONG)s);
        wd->Owner = 0;
        return FALSE;
    }
    wd->Put(L"WdArmed", 1); wd->Put(L"WdOwner", wd->Owner);
    return TRUE;
}

/* the driver's unload: end the thread (the owner turns the watchdog off on its way out) */
static VOID Op8WdStop(OP8_WD *wd)
{
    if (wd->Thread) { KeSetEvent(&wd->Quit, IO_NO_INCREMENT, FALSE); ZwWaitForSingleObject(wd->Thread, FALSE, NULL); ZwClose(wd->Thread); wd->Thread = NULL; }
}

#endif /* OP8_WD_H */
