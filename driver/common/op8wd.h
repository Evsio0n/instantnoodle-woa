/* SPDX-License-Identifier: MIT */
/* Per-driver APSS watchdog state. The caller supplies storage and callbacks for the thread and its work item. */
#ifndef OP8_WD_H
#define OP8_WD_H

#include <ntddk.h>

#define OP8_WD_PHYS         0x17C10000ULL
#define OP8_WD_OWNER        1u      /* armed here, disable on exit */
#define OP8_WD_JOINED       2u      /* already enabled, leave the configuration alone */

typedef struct _OP8_WD OP8_WD;
struct _OP8_WD {
    /* filled in by the driver before Op8WdStart */
    PDRIVER_OBJECT Driver;                          /* for the liveness work item (IoInitializeWorkItem) */
    PCWSTR LogPath;                                 /* beat log, e.g. L"\\??\\C:\\op8\\op8adsp-wd.log" */
    ULONG Tag;                                      /* pool tag of the work item */
    ULONG (*Ms)(VOID);                              /* monotonic milliseconds */
    VOID (*Say)(PCSTR fmt, ...);                    /* the driver's log */
    VOID (*Put)(PCWSTR name, ULONG v);              /* driver-specific status writer, or NULL */
    VOID (*Beat)(OP8_WD *wd, PCHAR text, size_t cb);   /* format driver status for each beat */
    ULONG (*Sgfsr)(VOID);                           /* sGFSR for WdSgfsr (NULL: 0) */
    volatile LONG *Stop;                            /* nonzero requests thread exit */
    ULONG *Stage, *Err;                             /* the driver's stage / error words for the beat line */
    /* state (Op8WdStart / Op8WdLoop) */
    volatile UCHAR *Wdt;
    ULONG Owner;                                    /* OP8_WD_OWNER or OP8_WD_JOINED once started, else 0 */
    HANDLE Thread, Log;
    KEVENT Quit;
    PIO_WORKITEM Item;
    volatile LONG ItemBusy, ItemRuns;
};

/* Call at PASSIVE_LEVEL. A failed start leaves this driver without a watchdog thread. */
BOOLEAN Op8WdStart(OP8_WD *wd);
VOID Op8WdStop(OP8_WD *wd);

/* Beat callbacks may write an extra line on the watchdog thread. */
VOID Op8WdLine(OP8_WD *wd, PCSTR fmt, ...);
ULONG Op8WdRd(OP8_WD *wd, ULONG off);
VOID Op8WdWr(OP8_WD *wd, ULONG off, ULONG v);

#endif /* OP8_WD_H */
