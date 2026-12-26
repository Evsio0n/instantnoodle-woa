/* SPDX-License-Identifier: MIT */
/* No direct sensor access or magnetometer reports. On ROOT\OP8SENS, convert
   op8slpi samples from \Callback\Op8Sensors to VHF reports for acceleration,
   light, rotation rate and proximity. HID features control local reporting.
   The service key holds diagnostics only. */
#include <ntddk.h>
#include <wdf.h>
#include <vhf.h>

/* selector values: 1-based position in the descriptor's selector list (white paper, "HID Selectors") */
enum { SEL_CONN_INTEGRATED = 1 };

enum { SEL_REPORT_NO_EVENTS = 1, SEL_REPORT_ALL_EVENTS = 2 };

enum { SEL_POWER_D0 = 2 };

enum { SEL_STATE_READY = 2, SEL_STATE_INITIALIZING = 5 };

enum { SEL_EVENT_STATE_CHANGED = 2, SEL_EVENT_DATA_UPDATED = 4, SEL_EVENT_POLL_RESPONSE = 5 };

#include "descriptor.h"
#include "op8sample.h"

/* report IDs */
enum { RID_ACCEL = 1, RID_ALS = 2, RID_GYRO = 3, RID_PROX = 4, NSENS = 4 };

#pragma pack(push, 1)

typedef struct {
    UCHAR id, conn, reporting, power, state;
    ULONG interval;
    USHORT sens;
    SHORT max, min;
} FEATURE; /* 15 */

typedef struct {
    UCHAR id, state, event;
    SHORT x, y, z;
    UCHAR shake;
} ACCEL_INPUT; /* 10 */

/* the light sensor reports lux only (no colour fields in the descriptor) */
typedef struct {
    UCHAR id, state, event;
    USHORT lux;
} ALS_INPUT; /* 5 */

typedef struct {
    UCHAR id, state, event;
    SHORT x, y, z;
} GYRO_INPUT; /* 9 */

/* The flag is Human Presence (0x04B1). Windows takes "detected" from that usage. It does not read Out Of Range (0x04B3). */
typedef struct {
    UCHAR id, state, event;
    UCHAR present;
    SHORT range;
} PROX_INPUT; /* 6 */

#pragma pack(pop)
C_ASSERT(sizeof(FEATURE) == 15);
C_ASSERT(sizeof(ACCEL_INPUT) == 10);
C_ASSERT(sizeof(ALS_INPUT) == 5);
C_ASSERT(sizeof(GYRO_INPUT) == 9);
C_ASSERT(sizeof(PROX_INPUT) == 6);

typedef struct {
    FEATURE f;

    union {
        UCHAR raw[16];
        ACCEL_INPUT accel;
        ALS_INPUT als;
        GYRO_INPUT gyro;
        PROX_INPUT prox;
    } in;

    ULONG inLen;
    BOOLEAN dirty, haveData;
    ULONG64 lastSent; /* KeQueryInterruptTime */
    ULONG samples, sent;
} SENSOR;

typedef struct {
    VHFHANDLE vhf;
    WDFTIMER timer;
    KSPIN_LOCK lock;
    SENSOR s[NSENS + 1]; /* indexed by report ID */
    PCALLBACK_OBJECT cb;
    PVOID cbReg;
    ULONG notified;
    NTSTATUS lastSubmit;
} DEVCTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVCTX, Ctx)

static PUNICODE_STRING ServiceKey;
static WCHAR KeyBuf[256];
static UNICODE_STRING Key;

static VOID SaveValue(PCWSTR name, ULONG v)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, Key.Buffer, name, REG_DWORD, &v, sizeof(v));
}

static VOID CopyOut(HID_XFER_PACKET *p, const VOID *src, ULONG n)
{
    if (n > p->reportBufferLen)
        n = p->reportBufferLen;
    RtlCopyMemory(p->reportBuffer, src, n);
}

static SENSOR *Sensor(DEVCTX *c, UCHAR id) { return id >= 1 && id <= NSENS ? &c->s[id] : NULL; }

static VOID EvtGetFeature(PVOID cctx, VHFOPERATIONHANDLE op, PVOID octx, PHID_XFER_PACKET p)
{
    UNREFERENCED_PARAMETER(octx);
    DEVCTX *c = cctx;
    NTSTATUS st = STATUS_SUCCESS;
    KIRQL irql;
    SENSOR *s = Sensor(c, p->reportId);
    KeAcquireSpinLock(&c->lock, &irql);
    /* The light sensor's feature report has one more byte, AutoBrightnessPreferred (usage 0x04E2), always 1 */
    UCHAR fb[sizeof(FEATURE) + 1];
    ULONG fn = sizeof(FEATURE);
    if (s) {
        RtlCopyMemory(fb, &s->f, sizeof(FEATURE));
        if (p->reportId == RID_ALS)
            fb[fn++] = 1;
    }
    if (s && p->reportBufferLen >= fn)
        CopyOut(p, fb, fn);
    else
        st = STATUS_INVALID_PARAMETER;
    KeReleaseSpinLock(&c->lock, irql);
    VhfAsyncOperationComplete(op, st);
}

static VOID EvtSetFeature(PVOID cctx, VHFOPERATIONHANDLE op, PVOID octx, PHID_XFER_PACKET p)
{
    UNREFERENCED_PARAMETER(octx);
    DEVCTX *c = cctx;
    NTSTATUS st = STATUS_SUCCESS;
    KIRQL irql;
    SENSOR *s = Sensor(c, p->reportId);
    KeAcquireSpinLock(&c->lock, &irql);
    if (s && p->reportBufferLen >= sizeof(FEATURE)) {
        const FEATURE f = *(const FEATURE *)p->reportBuffer;
        /* Six selectors each (0x0840..0x0845 and 0x0850..0x0855), numbered from 1. */
        if (f.reporting < 1 || f.reporting > 6 || f.power < 1 || f.power > 6)
            st = STATUS_INVALID_PARAMETER;
        else {
            s->f.reporting = f.reporting;
            s->f.power = f.power;
            s->f.interval = f.interval;
            s->f.sens = f.sens;
            /* Windows waits for a report after it starts a sensor. Proximity reports only changes, so repeat the latest sample. */
            if (s->haveData)
                s->dirty = TRUE;
        }
    } else
        st = STATUS_INVALID_PARAMETER;
    KeReleaseSpinLock(&c->lock, irql);
    if (!NT_SUCCESS(st))
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "op8sens: invalid SET_FEATURE report %u\n", p->reportId);
    VhfAsyncOperationComplete(op, st);
}

static VOID EvtGetInput(PVOID cctx, VHFOPERATIONHANDLE op, PVOID octx, PHID_XFER_PACKET p)
{
    UNREFERENCED_PARAMETER(octx);
    DEVCTX *c = cctx;
    NTSTATUS st = STATUS_SUCCESS;
    KIRQL irql;
    SENSOR *s = Sensor(c, p->reportId);
    UCHAR r[16];
    KeAcquireSpinLock(&c->lock, &irql);
    ULONG n = s ? s->inLen : 0;
    if (s && p->reportBufferLen >= n) {
        RtlCopyMemory(r, s->in.raw, n);
        r[2] = SEL_EVENT_POLL_RESPONSE;
    } else
        st = STATUS_INVALID_PARAMETER;
    KeReleaseSpinLock(&c->lock, irql);
    if (NT_SUCCESS(st))
        CopyOut(p, r, n);
    VhfAsyncOperationComplete(op, st);
}

static SHORT Clip16(LONGLONG v) { return (SHORT)(v > 32767 ? 32767 : v < -32767 ? -32767 : v); }

/* \Callback\Op8Sensors: a sample from op8slpi (PASSIVE_LEVEL). SEE / Android axes -> Windows units:
   accel G (Windows reports -gravity: face up z = -1 G), centi-G; gyro deg/s, centi; ALS deci-lux; proximity mm. */
static VOID OnSample(PVOID ctx, PVOID a1, PVOID a2)
{
    UNREFERENCED_PARAMETER(a2);
    DEVCTX *c = ctx;
    const OP8_SAMPLE *m = a1;
    KIRQL irql;
    if (!m)
        return;
    KeAcquireSpinLock(&c->lock, &irql);
    SENSOR *s = NULL;
    switch (m->kind) {
    case OP8_ACCEL:
        s = &c->s[RID_ACCEL]; /* m/s^2 x1000 -> centi-G, negated */
        s->in.accel.x = Clip16(-(LONGLONG)m->v[0] * 100 / 9807);
        s->in.accel.y = Clip16(-(LONGLONG)m->v[1] * 100 / 9807);
        s->in.accel.z = Clip16(-(LONGLONG)m->v[2] * 100 / 9807);
        break;
    case OP8_GYRO:
        s = &c->s[RID_GYRO]; /* rad/s x1000 -> centi-deg/s */
        s->in.gyro.x = Clip16((LONGLONG)m->v[0] * 5730 / 1000);
        s->in.gyro.y = Clip16((LONGLONG)m->v[1] * 5730 / 1000);
        s->in.gyro.z = Clip16((LONGLONG)m->v[2] * 5730 / 1000);
        break;
    case OP8_ALS:
        s = &c->s[RID_ALS]; /* lux x100 -> deci-lux */
        {
            LONGLONG l = m->v[0] / 10;
            s->in.als.lux = (USHORT)(l < 0 ? 0 : l > 65535 ? 65535 : l);
        }
        break;
    case OP8_PROX:
        s = &c->s[RID_PROX]; /* near -> present, 10 mm; far -> not present, 100 mm */
        s->in.prox.present = m->v[0] ? 1 : 0;
        s->in.prox.range = m->v[0] ? 10 : 100;
        s->dirty = TRUE;
        s->lastSent = 0;
        break;
    default:
        break;
    }
    if (s) {
        s->in.raw[1] = SEL_STATE_READY;
        s->haveData = TRUE;
        s->dirty = TRUE;
        s->samples++;
    }
    ULONG total = ++c->notified;
    KeReleaseSpinLock(&c->lock, irql);
    if ((total & 31) == 1) { /* diagnostics, PASSIVE_LEVEL here: per-sensor counters in the service key */
        static const PCWSTR nS[] = {L"", L"S1", L"S2", L"S3", L"S4"}, nT[] = {L"", L"T1", L"T2", L"T3", L"T4"},
                            nR[] = {L"", L"R1", L"R2", L"R3", L"R4"};
        for (UCHAR id = 1; id <= NSENS; id++) {
            SaveValue(nS[id], c->s[id].samples);
            SaveValue(nT[id], c->s[id].sent);
            SaveValue(nR[id], c->s[id].f.reporting | (ULONG)c->s[id].f.power << 8 | c->s[id].f.interval << 16);
        }
        SaveValue(L"Notified", total);
        SaveValue(L"LastSubmit", (ULONG)c->lastSubmit);
    }
}

/* Every 20 ms, check for pending samples. Zero interval selects the 100 ms default. */
static VOID EvtTick(WDFTIMER t)
{
    DEVCTX *c = Ctx(WdfTimerGetParentObject(t));
    ULONG64 now = KeQueryInterruptTime();
    for (UCHAR id = 1; id <= NSENS; id++) {
        UCHAR r[16];
        ULONG n = 0;
        KIRQL irql;
        KeAcquireSpinLock(&c->lock, &irql);
        SENSOR *s = &c->s[id];
        ULONG interval = s->f.interval ? s->f.interval : 100;
        if (s->dirty && s->f.reporting != SEL_REPORT_NO_EVENTS && now - s->lastSent >= (ULONG64)interval * 10000) {
            s->in.raw[2] = SEL_EVENT_DATA_UPDATED;
            n = s->inLen;
            RtlCopyMemory(r, s->in.raw, n);
            s->dirty = FALSE;
            s->lastSent = now;
        }
        KeReleaseSpinLock(&c->lock, irql);
        if (n && c->vhf) {
            HID_XFER_PACKET p;
            p.reportId = id;
            p.reportBuffer = r;
            p.reportBufferLen = n;
            NTSTATUS st = VhfReadReportSubmit(c->vhf, &p);
            c->lastSubmit = st;
            if (NT_SUCCESS(st))
                c->s[id].sent++;
        }
    }
}

static VOID EvtCleanup(WDFOBJECT o)
{
    DEVCTX *c = Ctx(o);
    if (c->cbReg) {
        ExUnregisterCallback(c->cbReg);
        c->cbReg = NULL;
    }
    if (c->cb) {
        ObDereferenceObject(c->cb);
        c->cb = NULL;
    }
    if (c->vhf) {
        VhfDelete(c->vhf, TRUE);
        c->vhf = NULL;
    }
}

static NTSTATUS EvtSelfManagedIoInit(WDFDEVICE d)
{
    DEVCTX *c = Ctx(d);
    NTSTATUS s = VhfStart(c->vhf);
    SaveValue(L"VhfStart", (ULONG)s);
    if (NT_SUCCESS(s))
        WdfTimerStart(c->timer, WDF_REL_TIMEOUT_IN_MS(20));
    return s;
}

static NTSTATUS EvtSelfManagedIoSuspend(WDFDEVICE d)
{
    WdfTimerStop(Ctx(d)->timer, TRUE);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtSelfManagedIoRestart(WDFDEVICE d)
{
    WdfTimerStart(Ctx(d)->timer, WDF_REL_TIMEOUT_IN_MS(20));
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(drv);
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceSelfManagedIoInit = EvtSelfManagedIoInit;
    pnp.EvtDeviceSelfManagedIoSuspend = EvtSelfManagedIoSuspend;
    pnp.EvtDeviceSelfManagedIoRestart = EvtSelfManagedIoRestart;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES a;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, DEVCTX);
    a.EvtCleanupCallback = EvtCleanup;
    WDFDEVICE d;
    NTSTATUS s = WdfDeviceCreate(&init, &a, &d);
    SaveValue(L"DeviceCreate", (ULONG)s);
    if (!NT_SUCCESS(s))
        return s;
    DEVCTX *c = Ctx(d);
    KeInitializeSpinLock(&c->lock);
    static const ULONG len[NSENS + 1] = {0, sizeof(ACCEL_INPUT), sizeof(ALS_INPUT), sizeof(GYRO_INPUT),
                                         sizeof(PROX_INPUT)};
    static const SHORT mx[NSENS + 1] = {0, 1600, (SHORT)65535, 32767, 1000}, mn[NSENS + 1] = {0, -1600, 0, -32767, 0};
    for (UCHAR id = 1; id <= NSENS; id++) {
        SENSOR *t = &c->s[id];
        t->f = (FEATURE){
            id, SEL_CONN_INTEGRATED, SEL_REPORT_ALL_EVENTS, SEL_POWER_D0, SEL_STATE_READY, 100, 1, mx[id], mn[id]};
        t->inLen = len[id];
        t->in.raw[0] = id;
        t->in.raw[1] = SEL_STATE_INITIALIZING;
        t->in.raw[2] = SEL_EVENT_STATE_CHANGED;
    }
    c->s[RID_PROX].in.prox.present = 0;
    c->s[RID_PROX].in.prox.range = 100;
    UNICODE_STRING cbn;
    RtlInitUnicodeString(&cbn, OP8_SAMPLE_CALLBACK);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &cbn, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL,
                               NULL); /* the name must outlive the handle ExCreateCallback closes */
    NTSTATUS cs = ExCreateCallback(&c->cb, &oa, TRUE, TRUE);
    if (NT_SUCCESS(cs))
        c->cbReg = ExRegisterCallback(c->cb, OnSample, c);
    /* Allow enumeration without a sample source. Input stays initializing until the first sample. */
    SaveValue(L"Callback", (ULONG)cs | (c->cbReg ? 0 : 1u << 31));
    WDF_TIMER_CONFIG tc;
    WDF_TIMER_CONFIG_INIT_PERIODIC(&tc, EvtTick, 20);
    WDF_OBJECT_ATTRIBUTES ta;
    WDF_OBJECT_ATTRIBUTES_INIT(&ta);
    ta.ParentObject = d;
    s = WdfTimerCreate(&tc, &ta, &c->timer);
    if (!NT_SUCCESS(s))
        return s;
    VHF_CONFIG v;
    VHF_CONFIG_INIT(&v, WdfDeviceWdmGetDeviceObject(d), sizeof(Desc), (PUCHAR)Desc);
    v.VhfClientContext = c;
    v.VendorID = 0x05C6;
    v.ProductID = 0x8250;
    v.VersionNumber = 1;
    v.EvtVhfAsyncOperationGetFeature = EvtGetFeature;
    v.EvtVhfAsyncOperationSetFeature = EvtSetFeature;
    v.EvtVhfAsyncOperationGetInputReport = EvtGetInput;
    s = VhfCreate(&v, &c->vhf);
    SaveValue(L"VhfCreate", (ULONG)s);
    SaveValue(L"DescBytes", sizeof(Desc));
    return s;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    if (reg->Length >= sizeof(KeyBuf))
        return STATUS_NAME_TOO_LONG;
    RtlCopyMemory(KeyBuf, reg->Buffer, reg->Length);
    KeyBuf[reg->Length / 2] = 0;
    Key.Buffer = KeyBuf;
    Key.Length = reg->Length;
    Key.MaximumLength = sizeof(KeyBuf);
    ServiceKey = &Key;
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    NTSTATUS s = WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
    SaveValue(L"DriverCreate", (ULONG)s);
    return s;
}
