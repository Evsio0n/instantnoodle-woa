/* SPDX-License-Identifier: MIT */
/* op8pd.sys runs only the op8pdk source-side keeper. No registry switches.
 * Log the initial PMIC state and append keeper messages to C:\op8\op8pdk.log.
 * The worker owns the log after startup. Stop it before releasing the GPU PDO,
 * mappings and service key path. */
#include "op8pd.h"
#include <ntstrsafe.h>

static PUNICODE_STRING Key;
static UNICODE_STRING KeyCopy, LogName;
static CHAR Log[16384];
SIZE_T At;
ULONG T0, KLastFlush;

VOID Put(PCWSTR n, ULONG v) { RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, Key->Buffer, n, REG_DWORD, &v, sizeof(v)); }
VOID Say(PCSTR f, ...) { va_list a; size_t left; va_start(a, f); RtlStringCbVPrintfExA(Log + At, sizeof(Log) - At, NULL, &left, 0, f, a); va_end(a); At = sizeof(Log) - left; }
ULONG Now(VOID) { return (ULONG)(KeQueryInterruptTime() / 10000); }

VOID KFlush(VOID)
{
    if (!At) return;
    OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    InitializeObjectAttributes(&oa, &LogName, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) { ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)At, NULL, NULL); ZwClose(h); }
    At = 0; KLastFlush = Now();
}

static VOID Peripheral(PCSTR name, ULONG id)
{
    ULONG own = 9; LONG ch = SpmiChannel(id, FALSE, &own), wch = SpmiChannel(id, TRUE, NULL);
    Say("%-6s %#05lx: channel %ld owner %lu (apps-writable channel %ld)", name, id, ch, own, wch);
    if (ch < 0) { Say("\n"); return; }
    Say(" TYPE %02x SUBTYPE %02x  INT RT %02x EN %02x LATCHED %02x POL_H %02x POL_L %02x TYPE %02x", R8(ch, 4), R8(ch, 5),
        R8(ch, 0x10), R8(ch, 0x15), R8(ch, 0x18), R8(ch, 0x12), R8(ch, 0x13), R8(ch, 0x11));
    volatile UCHAR *w = Map(SPMI_CHNLS + 0x10000ULL * (ULONG)ch, 0x1000, FALSE);
    if (w) { Say("  arb ACC_ENABLE %lx IRQ_STATUS %lx", Rd(w, 0x100), Rd(w, 0x104)); MmUnmapIoSpace((PVOID)w, 0x1000); }
    Say("\n");
}

static VOID Unload(PDRIVER_OBJECT d)
{
    UNREFERENCED_PARAMETER(d);
    KeeperStop();
    GpuRelease();
    FsaUnmap();
    UnmapPages();
    if (KeyCopy.Buffer) ExFreePoolWithTag(KeyCopy.Buffer, 'dp8o');
}

NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING r)
{
    /* a private copy of the service key: the keeper thread outlives DriverEntry's registry path buffer */
    KeyCopy.Buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, r->Length + sizeof(WCHAR), 'dp8o');
    if (!KeyCopy.Buffer) return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(KeyCopy.Buffer, r->Buffer, r->Length); KeyCopy.Buffer[r->Length / sizeof(WCHAR)] = 0;
    KeyCopy.Length = r->Length; KeyCopy.MaximumLength = r->Length + sizeof(WCHAR);
    Key = &KeyCopy; d->DriverUnload = Unload;
    Say("op8pd mode %lu\n", 10UL);
    Peripheral("typec", 0x215); Peripheral("pdphy", 0x217); Peripheral("dcdc", 0x211); Peripheral("usbin", 0x213);
    {   /* PM8150 LDO2 (SID 0 0x4100): vdd-pdphy and USB HS PHY vdda33 */
        LONG l2 = SpmiChannel(0x041, FALSE, NULL);
        if (l2 >= 0) Say("pm8150 L2: TYPE %02x SUBTYPE %02x STATUS1 %02x STATUS2 %02x VSET %02x%02x MODE %02x EN_CTL %02x\n", R8(l2, 4), R8(l2, 5),
                         R8(l2, 8), R8(l2, 9), R8(l2, 0x41), R8(l2, 0x40), R8(l2, 0x45), R8(l2, 0x46));
        else Say("pm8150 L2: no channel\n");
    }
    LONG pd = SpmiChannel(0x217, FALSE, NULL), tc = SpmiChannel(0x215, FALSE, NULL);
    if (pd >= 0) {
        Say("pdphy: MSG_CONFIG %02x TX_SIZE %02x TX_CONTROL %02x EN_CONTROL %02x RX_SIZE %02x RX_STATUS %02x RX_ACK %02x FRAME_FILTER %02x BIST %02x\n",
            R8(pd, 0x40), R8(pd, 0x42), R8(pd, 0x44), R8(pd, 0x46), R8(pd, 0x48), R8(pd, 0x4a), R8(pd, 0x4b), R8(pd, 0x4c), R8(pd, 0x4e));
        Say("pdphy RX buffer:"); for (UCHAR i = 0; i < 16; i++) Say(" %02x", R8(pd, 0x80 + i)); Say("\n");
    }
    if (tc >= 0) {
        UCHAR misc = R8(tc, 0x0b);
        Say("typec: SNK %02x SRC %02x SM %02x SM_STATUS %02x MISC %02x (cc %u orientation %u %s vbus %u) MODE_CFG %02x VCONN %02x\n", R8(tc, 6), R8(tc, 8),
            R8(tc, 9), R8(tc, 0x0a), misc, misc & 1, misc >> 1 & 1, misc >> 6 & 1 ? "source" : "sink", misc >> 5 & 1, R8(tc, 0x44), R8(tc, 0x46));
        Say("typec: CCOUT %02x CRUDE %02x EXIT %02x CURRSRC %02x DEBUG_ACCESS %02x  0x40..0x4f:", R8(tc, 0x48), R8(tc, 0x4e), R8(tc, 0x50), R8(tc, 0x52), R8(tc, 0x4c));
        for (UCHAR r = 0x40; r < 0x50; r++) Say(" %02x", R8(tc, r)); Say("\n");
    }
    T0 = Now(); Pd = SpmiChannel(0x217, TRUE, NULL);

    RtlInitUnicodeString(&LogName, L"\\??\\C:\\op8\\op8pdk.log");
    Say("keeper start\n"); KFlush();
    NTSTATUS s=KeeperStart();
    if (!NT_SUCCESS(s)) { Unload(d); return s; }
    Put(L"Err", 0);
    return STATUS_SUCCESS;
}
