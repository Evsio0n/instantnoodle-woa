/* SPDX-License-Identifier: MIT */
/* op8gnss.c -- see op8gnss.h. */
#include <ntddk.h>
#include <windef.h>
#include <wdf.h>
#include <initguid.h>
#include <devguid.h>
#include <gnssdriver.h>
#include "mdm.h"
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

static ULONG Wanted(struct op8gnss *g) /* (with the lock) */
{
    ULONG want = 0;
    for (ULONG i = 0; i < SESSIONS; i++)
        if (g->session[i].file && !g->session[i].done && (!want || g->session[i].interval < want))
            want = g->session[i].interval;
    return want;
}

ULONG Op8GnssWant(struct op8gnss *g)
{
    KIRQL irql;
    ULONG want;
    KeAcquireSpinLock(&g->lock, &irql);
    want = Wanted(g);
    KeReleaseSpinLock(&g->lock, irql);
    return want;
}

/* Sessions given up: one by its number, or all of a handle that is closed; with none left the last place is wiped. */
static BOOLEAN EndSessions(struct op8gnss *g, WDFFILEOBJECT file, const ULONG *id)
{
    KIRQL irql;
    BOOLEAN any = FALSE, left = FALSE;
    KeAcquireSpinLock(&g->lock, &irql);
    for (ULONG i = 0; i < SESSIONS; i++) {
        if (g->session[i].file == file && file && (!id || g->session[i].id == *id)) {
            RtlZeroMemory(&g->session[i], sizeof(g->session[i]));
            any = TRUE;
        }
        left = left || g->session[i].file;
    }
    if (!left)
        RtlSecureZeroMemory(&g->fix, sizeof(g->fix));
    KeReleaseSpinLock(&g->lock, irql);
    if (any)
        KeSetEvent(g->wake, IO_NO_INCREMENT, FALSE);
    return any;
}

static void Number(double *to, const struct mdm_fix *f, ULONG which)
{
    if (f->has >> which & 1)
        RtlCopyMemory(to, &f->number[which], sizeof(*to)); /* (the bits: no floating point here) */
}

/* the place as the location service reads it; zero where the receiver said nothing, as the header has no "unknown" */
static void FillPlace(GNSS_EVENT_2 *e, const struct mdm_fix *f, ULONG id)
{
    GNSS_FIXDATA_2 *d = &e->FixData2;
    ULONGLONG at;
    LARGE_INTEGER now;
    e->Size = FIELD_OFFSET(GNSS_EVENT_2, FixData2) + sizeof(*d);
    e->Version = GNSS_DRIVER_VERSION_6;
    e->EventType = GNSS_Event_FixAvailable_2;
    e->EventDataSize = sizeof(*d);
    d->Size = sizeof(*d);
    d->Version = GNSS_DRIVER_VERSION_6;
    d->FixSessionID = id;
    KeQuerySystemTimePrecise(&now);
    at = f->utc_ms ? f->utc_ms * 10000 + 116444736000000000ull : (ULONGLONG)now.QuadPart;
    d->FixTimeStamp.dwLowDateTime = (ULONG)at;
    d->FixTimeStamp.dwHighDateTime = (ULONG)(at >> 32);
    d->IsFinalFix = f->status == 0;
    d->FixStatus = STATUS_SUCCESS;
    d->FixLevelOfDetails = GNSS_FIXDETAIL_BASIC | GNSS_FIXDETAIL_ACCURACY | GNSS_FIXDETAIL_SATELLITE;
    d->BasicData.Size = sizeof(d->BasicData);
    d->BasicData.Version = GNSS_DRIVER_VERSION_6;
    Number(&d->BasicData.Latitude, f, MDM_FIX_LATITUDE);
    Number(&d->BasicData.Longitude, f, MDM_FIX_LONGITUDE);
    Number(&d->BasicData.Altitude, f, MDM_FIX_ALTITUDE);
    Number(&d->BasicData.AltitudeEllipsoid, f, MDM_FIX_ELLIPSOID);
    Number(&d->BasicData.Speed, f, MDM_FIX_SPEED);
    Number(&d->BasicData.Heading, f, MDM_FIX_HEADING);
    d->AccuracyData.Size = sizeof(d->AccuracyData);
    d->AccuracyData.Version = GNSS_DRIVER_VERSION_6;
    Number(&d->AccuracyData.HorizontalAccuracy, f, MDM_FIX_ERROR);
    Number(&d->AccuracyData.HorizontalErrorMajorAxis, f, MDM_FIX_ERROR_MAJOR);
    Number(&d->AccuracyData.HorizontalErrorMinorAxis, f, MDM_FIX_ERROR_MINOR);
    Number(&d->AccuracyData.HorizontalErrorAngle, f, MDM_FIX_ERROR_ANGLE);
    Number(&d->AccuracyData.HeadingAccuracy, f, MDM_FIX_HEADING_ERROR);
    Number(&d->AccuracyData.AltitudeAccuracy, f, MDM_FIX_ALTITUDE_ERROR);
    Number(&d->AccuracyData.SpeedAccuracy, f, MDM_FIX_SPEED_ERROR);
    d->AccuracyData.HorizontalConfidence = f->confidence;
    d->AccuracyData.AltitudeConfidence = f->altitude_confidence;
    Number(&d->AccuracyData.PositionDilutionOfPrecision, f, MDM_FIX_PDOP);
    Number(&d->AccuracyData.HorizontalDilutionOfPrecision, f, MDM_FIX_HDOP);
    Number(&d->AccuracyData.VerticalDilutionOfPrecision, f, MDM_FIX_VDOP);
    d->SatelliteData.Size = sizeof(d->SatelliteData);
    d->SatelliteData.Version = GNSS_DRIVER_VERSION_6;
    d->SatelliteData.SatelliteCount = f->sky.n;
    for (ULONG i = 0; i < f->sky.n && i < GNSS_MAXSATELLITE; i++) {
        GNSS_SATELLITEINFO *s = &d->SatelliteData.SatelliteArray[i];
        s->SatelliteId = f->sky.sat[i].id;
        s->UsedInPositiong = f->sky.sat[i].used;
        RtlCopyMemory(&s->Elevation, &f->sky.sat[i].elevation, sizeof(double));
        RtlCopyMemory(&s->Azimuth, &f->sky.sat[i].azimuth, sizeof(double));
        RtlCopyMemory(&s->SignalToNoiseRatio, &f->sky.sat[i].signal, sizeof(double));
    }
}

/* A request for a session's next place: completed when there is one it has not had. FALSE: it has to wait. */
static void Refused(struct op8gnss *g, WDFREQUEST request, NTSTATUS s)
{
    WDF_REQUEST_PARAMETERS q;
    struct op8gnss_refused r;
    KIRQL irql;
    WDF_REQUEST_PARAMETERS_INIT(&q);
    WdfRequestGetParameters(request, &q);
    r.code = q.Parameters.DeviceIoControl.IoControlCode;
    r.status = s;
    r.in = (ULONG)q.Parameters.DeviceIoControl.InputBufferLength;
    r.out = (ULONG)q.Parameters.DeviceIoControl.OutputBufferLength;
    KeAcquireSpinLock(&g->lock, &irql);
    if (g->refused.code != r.code || g->refused.status != r.status) {
        g->refused = r;
        g->refused_new = TRUE;
    }
    KeReleaseSpinLock(&g->lock, irql);
}

BOOLEAN Op8GnssRefused(struct op8gnss *g, struct op8gnss_refused *out)
{
    KIRQL irql;
    BOOLEAN any;
    KeAcquireSpinLock(&g->lock, &irql);
    any = g->refused_new;
    *out = g->refused;
    g->refused_new = FALSE;
    KeReleaseSpinLock(&g->lock, irql);
    return any;
}

static BOOLEAN Answer(struct op8gnss *g, WDFREQUEST request)
{
    const ULONG bytes = FIELD_OFFSET(GNSS_EVENT_2, FixData2) + sizeof(GNSS_FIXDATA_2);
    ULONG *in = NULL, id = 0;
    GNSS_EVENT_2 *out = NULL;
    NTSTATUS s = WdfRequestRetrieveInputBuffer(request, sizeof(ULONG), (PVOID *)&in, NULL);
    KIRQL irql;
    BOOLEAN wait = FALSE;
    if (NT_SUCCESS(s)) {
        id = *in; /* (the same buffer takes the answer) */
        s = WdfRequestRetrieveOutputBuffer(request, bytes, (PVOID *)&out, NULL);
    }
    if (NT_SUCCESS(s)) {
        struct session *k = NULL;
        KeAcquireSpinLock(&g->lock, &irql);
        for (ULONG i = 0; i < SESSIONS; i++)
            if (g->session[i].file && g->session[i].file == WdfRequestGetFileObject(request) && g->session[i].id == id)
                k = &g->session[i];
        if (!k) {
            s = STATUS_CANCELLED; /* (stopped, or never started) */
        } else if (!g->fix.serial || k->serial == g->fix.serial || k->done) {
            wait = TRUE;
        } else {
            RtlZeroMemory(out, bytes);
            FillPlace(out, &g->fix, id);
            k->serial = g->fix.serial;
            k->done = k->type == GNSS_FixSession_SingleShot && g->fix.status == 0;
        }
        KeReleaseSpinLock(&g->lock, irql);
    }
    if (wait)
        return FALSE;
    if (!NT_SUCCESS(s) && s != STATUS_CANCELLED)
        Refused(g, request, s);
    WdfRequestCompleteWithInformation(request, s, NT_SUCCESS(s) ? bytes : 0);
    return TRUE;
}

static void Move(WDFQUEUE from, WDFQUEUE to, struct op8gnss *g) /* (g: answered first where it can be) */
{
    WDFREQUEST request;
    while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(from, &request))) {
        NTSTATUS s;
        if (g && Answer(g, request))
            continue;
        s = WdfRequestForwardToIoQueue(request, to);
        if (!NT_SUCCESS(s))
            WdfRequestComplete(request, s);
    }
}

/* The waiting requests looked at once each: after a new place, and after a session's end. */
static void AnswerRequests(struct op8gnss *g)
{
    Move(g->fixes, g->hold, g);
    Move(g->hold, g->fixes, NULL);
}

void Op8GnssTell(struct op8gnss *g, const struct mdm_fix *f)
{
    KIRQL irql;
    BOOLEAN any;
    KeAcquireSpinLock(&g->lock, &irql);
    any = Wanted(g) != 0;
    if (any)
        g->fix = *f;
    KeReleaseSpinLock(&g->lock, irql);
    if (any)
        AnswerRequests(g);
}

/* A session begun, or its interval changed (MODIFY). One of each kind at a time, as the capability says. */
static NTSTATUS Begin(struct op8gnss *g, WDFFILEOBJECT file, const GNSS_FIXSESSION_PARAM *q, BOOLEAN change)
{
    struct session *k = NULL;
    NTSTATUS s = STATUS_SUCCESS;
    ULONG interval = 1000;
    KIRQL irql;
    if (q->SessionType != GNSS_FixSession_SingleShot && q->SessionType != GNSS_FixSession_ContinuousTracking)
        return STATUS_NOT_SUPPORTED;
    /* (the header does not say the interval's unit: below 100 it can only be seconds) */
    if (q->SessionType == GNSS_FixSession_ContinuousTracking)
        interval = q->ContinuousParam.PreferredInterval < 100 ? q->ContinuousParam.PreferredInterval * 1000
                                                              : q->ContinuousParam.PreferredInterval;
    interval = interval < 1000 ? 1000 : interval > 3600000 ? 3600000 : interval;
    KeAcquireSpinLock(&g->lock, &irql);
    for (ULONG i = 0; i < SESSIONS; i++) {
        if (g->session[i].file && (change ? g->session[i].file == file && g->session[i].id == q->FixSessionID
                                          : g->session[i].type == q->SessionType)) {
            k = &g->session[i];
            s = change ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
            break;
        }
        if (!change && !g->session[i].file && !k)
            k = &g->session[i];
    }
    if (!k)
        s = change ? STATUS_NOT_FOUND : STATUS_INSUFFICIENT_RESOURCES;
    if (NT_SUCCESS(s)) {
        k->id = q->FixSessionID;
        k->type = q->SessionType;
        k->interval = interval;
        k->done = FALSE;
        if (!change)
            k->serial = g->fix.serial; /* (a place from before it is not its) */
        k->file = file;
    }
    KeReleaseSpinLock(&g->lock, irql);
    if (NT_SUCCESS(s))
        KeSetEvent(g->wake, IO_NO_INCREMENT, FALSE);
    return s;
}

static VOID Ioctl(WDFQUEUE queue, WDFREQUEST request, size_t out_n, size_t in_n, ULONG code)
{
    struct op8gnss *g = Child(WdfIoQueueGetDevice(queue))->g;
    WDFFILEOBJECT file = WdfRequestGetFileObject(request);
    NTSTATUS s = STATUS_NOT_SUPPORTED;
    ULONG_PTR done = 0;
    PVOID b = NULL;
    UNREFERENCED_PARAMETER(out_n);
    UNREFERENCED_PARAMETER(in_n);
    switch (code) {
    case IOCTL_GNSS_SEND_PLATFORM_CAPABILITY: /* what Windows can do for a receiver: nothing here depends on it */
        s = WdfRequestRetrieveInputBuffer(request, sizeof(GNSS_PLATFORM_CAPABILITY), &b, NULL);
        break;
    case IOCTL_GNSS_GET_DEVICE_CAPABILITY:
        s = WdfRequestRetrieveOutputBuffer(request, sizeof(GNSS_DEVICE_CAPABILITY), &b, NULL);
        if (NT_SUCCESS(s)) { /* places once or again and again; no geofences, no assistance, no SUPL */
            GNSS_DEVICE_CAPABILITY *c = b;
            RtlZeroMemory(c, sizeof(*c));
            c->Size = sizeof(*c);
            c->Version = GNSS_DRIVER_VERSION_6;
            c->SupportContinuousTracking = TRUE;
            done = sizeof(*c);
        }
        break;
    case IOCTL_GNSS_GET_CHIPSETINFO:
        s = WdfRequestRetrieveOutputBuffer(request, sizeof(GNSS_CHIPSETINFO), &b, NULL);
        if (NT_SUCCESS(s)) {
            GNSS_CHIPSETINFO *c = b;
            RtlZeroMemory(c, sizeof(*c));
            c->Size = sizeof(*c);
            c->Version = GNSS_DRIVER_VERSION_6;
            RtlCopyMemory(c->ManufacturerID, L"Qualcomm", sizeof(L"Qualcomm"));
            RtlCopyMemory(c->HardwareID, L"SDX55", sizeof(L"SDX55"));
            done = sizeof(*c);
        }
        break;
    case IOCTL_GNSS_SEND_DRIVERCOMMAND:
        s = WdfRequestRetrieveInputBuffer(request, FIELD_OFFSET(GNSS_DRIVERCOMMAND_PARAM, CommandData) + sizeof(BOOL),
                                          &b, NULL);
        if (NT_SUCCESS(s)) { /* the location switch turned off ends what this program started */
            GNSS_DRIVERCOMMAND_PARAM *c = b;
            if (c->CommandType != GNSS_SetLocationServiceEnabled)
                s = STATUS_NOT_SUPPORTED;
            else if (!*(UNALIGNED BOOL *)c->CommandData && EndSessions(g, file, NULL))
                AnswerRequests(g);
        }
        break;
    case IOCTL_GNSS_START_FIXSESSION:
    case IOCTL_GNSS_MODIFY_FIXSESSION:
        s = WdfRequestRetrieveInputBuffer(request, sizeof(GNSS_FIXSESSION_PARAM), &b, NULL);
        if (NT_SUCCESS(s))
            s = Begin(g, file, b, code == IOCTL_GNSS_MODIFY_FIXSESSION);
        break;
    case IOCTL_GNSS_STOP_FIXSESSION:
        s = WdfRequestRetrieveInputBuffer(request, sizeof(GNSS_STOPFIXSESSION_PARAM), &b, NULL);
        if (NT_SUCCESS(s)) {
            s = EndSessions(g, file, &((GNSS_STOPFIXSESSION_PARAM *)b)->FixSessionID) ? STATUS_SUCCESS
                                                                                      : STATUS_NOT_FOUND;
            AnswerRequests(g);
        }
        break;
    case IOCTL_GNSS_GET_FIXDATA:
        if (Answer(g, request))
            return;
        s = WdfRequestForwardToIoQueue(request, g->fixes);
        if (NT_SUCCESS(s)) {
            AnswerRequests(g); /* (a place, or the session's end, may have come in between) */
            return;
        }
        break;
    case IOCTL_GNSS_LISTEN_ERROR:
    case IOCTL_GNSS_LISTEN_AGNSS:
    case IOCTL_GNSS_LISTEN_NI:
    case IOCTL_GNSS_LISTEN_NMEA:
    case IOCTL_GNSS_LISTEN_DRIVER_REQUEST:
        s = WdfRequestForwardToIoQueue(request, g->listeners);
        if (NT_SUCCESS(s))
            return;
        break;
    default:
        break;
    }
    if (!NT_SUCCESS(s))
        Refused(g, request, s);
    WdfRequestCompleteWithInformation(request, s, NT_SUCCESS(s) ? done : 0);
}

static VOID FileCleanup(WDFFILEOBJECT file)
{
    struct op8gnss *g = Child(WdfFileObjectGetDevice(file))->g;
    WDFREQUEST request;
    EndSessions(g, file, NULL);
    AnswerRequests(g); /* (its requests for places have no session any more) */
    while (NT_SUCCESS(WdfIoQueueRetrieveRequestByFileObject(g->listeners, file, &request)))
        WdfRequestComplete(request, STATUS_CANCELLED);
}

NTSTATUS Op8GnssCreate(WDFDEVICE modem, PKEVENT wake, struct op8gnss **out)
{
    DECLARE_CONST_UNICODE_STRING(id, L"OP8MDM\\GNSS");
    DECLARE_CONST_UNICODE_STRING(instance, L"0");
    DECLARE_CONST_UNICODE_STRING(text, L"OnePlus 8 GPS (SDX55, op8mdm)");
    DECLARE_CONST_UNICODE_STRING(place, L"OnePlus 8 modem");
    DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_FILEOBJECT_CONFIG files;
    WDF_IO_QUEUE_CONFIG queue;
    WDF_DEVICE_PNP_CAPABILITIES caps;
    WDFDEVICE dev = NULL;
    struct op8gnss *g;
    NTSTATUS s;
    PWDFDEVICE_INIT init = WdfPdoInitAllocate(modem);
    if (!init)
        return STATUS_INSUFFICIENT_RESOURCES;
    g = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*g), 'sng8');
    s = g ? WdfPdoInitAssignRawDevice(init, &GUID_DEVCLASS_SENSOR) : STATUS_INSUFFICIENT_RESOURCES;
    if (NT_SUCCESS(s))
        s = WdfDeviceInitAssignSDDLString(init, &sddl);
    if (NT_SUCCESS(s))
        s = WdfPdoInitAssignDeviceID(init, &id);
    if (NT_SUCCESS(s))
        s = WdfPdoInitAddHardwareID(init, &id);
    if (NT_SUCCESS(s))
        s = WdfPdoInitAssignInstanceID(init, &instance);
    if (NT_SUCCESS(s))
        s = WdfPdoInitAddDeviceText(init, &text, &place, 0x409);
    if (NT_SUCCESS(s)) {
        WdfPdoInitSetDefaultLocale(init, 0x409);
        WdfDeviceInitSetDeviceType(init, FILE_DEVICE_UNKNOWN);
        WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, TRUE);
        WDF_FILEOBJECT_CONFIG_INIT(&files, WDF_NO_EVENT_CALLBACK, WDF_NO_EVENT_CALLBACK, FileCleanup);
        WdfDeviceInitSetFileObjectConfig(init, &files, WDF_NO_OBJECT_ATTRIBUTES);
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, CHILD);
        s = WdfDeviceCreate(&init, &attrs, &dev);
    }
    if (!NT_SUCCESS(s)) {
        if (init)
            WdfDeviceInitFree(init);
        if (g)
            ExFreePoolWithTag(g, 'sng8');
        return s;
    }
    Child(dev)->g = g;
    KeInitializeSpinLock(&g->lock);
    g->wake = wake;
    WDF_DEVICE_PNP_CAPABILITIES_INIT(&caps);
    caps.Removable = WdfFalse;
    caps.SurpriseRemovalOK = WdfTrue; /* (it goes with the modem, never by hand) */
    caps.UniqueID = WdfFalse;
    caps.NoDisplayInUI = WdfTrue;
    WdfDeviceSetPnpCapabilities(dev, &caps);
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
    queue.EvtIoDeviceControl = Ioctl;
    s = WdfIoQueueCreate(dev, &queue, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    WDF_IO_QUEUE_CONFIG_INIT(&queue, WdfIoQueueDispatchManual);
    if (NT_SUCCESS(s))
        s = WdfIoQueueCreate(dev, &queue, WDF_NO_OBJECT_ATTRIBUTES, &g->fixes);
    if (NT_SUCCESS(s))
        s = WdfIoQueueCreate(dev, &queue, WDF_NO_OBJECT_ATTRIBUTES, &g->hold);
    if (NT_SUCCESS(s))
        s = WdfIoQueueCreate(dev, &queue, WDF_NO_OBJECT_ATTRIBUTES, &g->listeners);
    if (NT_SUCCESS(s))
        s = WdfDeviceCreateDeviceInterface(dev, &GUID_DEVINTERFACE_GNSS, NULL);
    if (NT_SUCCESS(s))
        s = WdfFdoAddStaticChild(modem, dev);
    if (!NT_SUCCESS(s)) {
        WdfObjectDelete(dev);
        ExFreePoolWithTag(g, 'sng8');
        return s;
    }
    *out = g;
    return STATUS_SUCCESS;
}

void Op8GnssFree(struct op8gnss *g)
{
    RtlSecureZeroMemory(&g->fix, sizeof(g->fix));
    ExFreePoolWithTag(g, 'sng8');
}
