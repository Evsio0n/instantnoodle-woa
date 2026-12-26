/* SPDX-License-Identifier: MIT */
/* No hardware programming, volume node or notification events. PortCls exposes
   stereo render and mono capture on ROOT\OP8AUDIO, both 48 kHz 16-bit PCM.
   Pass WaveRT rings to op8adsp over \Callback\Op8Audio and report its byte
   positions to the engine. The service key holds diagnostics only. */
#include <initguid.h>
#include <portcls.h>
#include <ksmedia.h>
#include "op8audio_shared.h"

#define TAG 'oA8P'

extern "C" void __cdecl _purecall(void) { KeBugCheckEx(0x4F504155, 0, 0, 0, 0); } /* 'OPAU' */

void *__cdecl operator new(size_t n, ULONG tag) noexcept { return ExAllocatePool2(POOL_FLAG_NON_PAGED, n, tag); }

void __cdecl operator delete(void *p)
{
    if (p)
        ExFreePoolWithTag(p, TAG);
}

void __cdecl operator delete(void *p, size_t)
{
    if (p)
        ExFreePoolWithTag(p, TAG);
}

/* One stream per direction. Keep a timed-out mapping and its port alive
   across stream destruction until the worker gives up the buffer. */
struct ENDPOINT {
    OP8_AUDIO_SHARED Shared;
    volatile LONG Open;
    PPORTWAVERTSTREAM HeldPort;
    PMDL HeldMdl;
    PUCHAR HeldVa;

    BOOLEAN Reclaim()
    {
        if (InterlockedCompareExchange(&Shared.Streaming, 0, 0))
            return FALSE;
        if (HeldPort) {
            Shared.Ring = NULL;
            Shared.RingBytes = 0;
            HeldPort->UnmapAllocatedPages(HeldVa, HeldMdl);
            HeldPort->FreePagesFromMdl(HeldMdl);
            HeldPort->Release();
            HeldPort = NULL;
            HeldMdl = NULL;
            HeldVa = NULL;
        }
        return TRUE;
    }
};

static ENDPOINT *Render, *Record;
static PCALLBACK_OBJECT AudioCb;
static PUNICODE_STRING SvcKey;
static WCHAR SvcKeyBuf[256];
static UNICODE_STRING SvcKeyStr;

static VOID SaveValue(PCWSTR name, ULONG v)
{
    if (SvcKey)
        RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, SvcKey->Buffer, name, REG_DWORD, &v, sizeof(v));
}

static BOOLEAN CallbackOpen(VOID)
{
    if (AudioCb)
        return TRUE;
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, OP8_AUDIO_CALLBACK);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    NTSTATUS s = ExCreateCallback(&AudioCb, &oa, TRUE, TRUE);
    SaveValue(L"CallbackStatus", (ULONG)s);
    return NT_SUCCESS(s);
}

/* ---- descriptors ---- */
static KSDATARANGE_AUDIO RangeStream[] = {
    {{sizeof(KSDATARANGE_AUDIO), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
      STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)},
     2,
     16,
     16,
     48000,
     48000}};
static PKSDATARANGE RangeStreamPtrs[] = {PKSDATARANGE(&RangeStream[0])};
static KSDATARANGE RangeBridge[] = {{sizeof(KSDATARANGE), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
                                     STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
                                     STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)}};
static PKSDATARANGE RangeBridgePtrs[] = {&RangeBridge[0]};

static PCPIN_DESCRIPTOR WavePins[] = {
    {1,
     1,
     0,
     NULL,
     {0, NULL, 0, NULL, 1, RangeStreamPtrs, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, NULL, 0}},
    {0,
     0,
     0,
     NULL,
     {0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0}},
};
static PCCONNECTION_DESCRIPTOR WaveConnections[] = {{PCFILTER_NODE, 0, PCFILTER_NODE, 1}};
static PCFILTER_DESCRIPTOR WaveFilter = {
    0, NULL, sizeof(PCPIN_DESCRIPTOR), 2, WavePins, sizeof(PCNODE_DESCRIPTOR), 0, NULL, 1, WaveConnections, 0, NULL};

static PCPIN_DESCRIPTOR TopoPins[] = {
    {0,
     0,
     0,
     NULL,
     {0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0}},
    {0,
     0,
     0,
     NULL,
     {0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_SPEAKER, NULL,
      0}},
};
static PCCONNECTION_DESCRIPTOR TopoConnections[] = {{PCFILTER_NODE, 0, PCFILTER_NODE, 1}};
static PCFILTER_DESCRIPTOR TopoFilter = {
    0, NULL, sizeof(PCPIN_DESCRIPTOR), 2, TopoPins, sizeof(PCNODE_DESCRIPTOR), 0, NULL, 1, TopoConnections, 0, NULL};

/* capture: the main microphone, 48 kHz 16-bit mono */
static KSDATARANGE_AUDIO RangeCap[] = {
    {{sizeof(KSDATARANGE_AUDIO), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
      STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)},
     1,
     16,
     16,
     48000,
     48000}};
static PKSDATARANGE RangeCapPtrs[] = {PKSDATARANGE(&RangeCap[0])};
static PCPIN_DESCRIPTOR WaveInPins[] = {
    {0,
     0,
     0,
     NULL,
     {0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0}},
    {1,
     1,
     0,
     NULL,
     {0, NULL, 0, NULL, 1, RangeCapPtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, NULL, 0}},
};
static PCCONNECTION_DESCRIPTOR WaveInConnections[] = {{PCFILTER_NODE, 0, PCFILTER_NODE, 1}};
static PCFILTER_DESCRIPTOR WaveInFilter = {
    0,    NULL, sizeof(PCPIN_DESCRIPTOR), 2, WaveInPins, sizeof(PCNODE_DESCRIPTOR), 0,
    NULL, 1,    WaveInConnections,        0, NULL};
static PCPIN_DESCRIPTOR TopoMicPins[] = {
    {0,
     0,
     0,
     NULL,
     {0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_MICROPHONE, NULL,
      0}},
    {0,
     0,
     0,
     NULL,
     {0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0}},
};
static PCFILTER_DESCRIPTOR TopoMicFilter = {
    0, NULL, sizeof(PCPIN_DESCRIPTOR), 2, TopoMicPins, sizeof(PCNODE_DESCRIPTOR), 0, NULL, 1, TopoConnections, 0, NULL};

/* ---- a small IUnknown base ---- */
#define REFCOUNT_IMPL                                                           \
    LONG Ref = 1;                                                               \
    STDMETHODIMP_(ULONG) AddRef() { return (ULONG)InterlockedIncrement(&Ref); } \
    STDMETHODIMP_(ULONG) Release()                                              \
    {                                                                           \
        LONG r = InterlockedDecrement(&Ref);                                    \
        if (!r)                                                                 \
            delete this;                                                        \
        return (ULONG)r;                                                        \
    }

/* ---- topology miniport ---- */
class CTopo : public IMiniportTopology
{
  public:
    REFCOUNT_IMPL
    PPCFILTER_DESCRIPTOR Desc = &TopoFilter;
    virtual ~CTopo() = default;

    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID *out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown) || IsEqualGUIDAligned(iid, IID_IMiniport) ||
            IsEqualGUIDAligned(iid, IID_IMiniportTopology)) {
            *out = (IMiniportTopology *)this;
            AddRef();
            return STATUS_SUCCESS;
        }
        *out = NULL;
        return STATUS_INVALID_PARAMETER;
    }

    STDMETHODIMP_(NTSTATUS) GetDescription(PPCFILTER_DESCRIPTOR *d)
    {
        *d = Desc;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID, PULONG)
    {
        return STATUS_NOT_IMPLEMENTED;
    }

    /* Static pins and connections need no hardware initialization. */
    STDMETHODIMP_(NTSTATUS) Init(PUNKNOWN, PRESOURCELIST, PPORTTOPOLOGY) { return STATUS_SUCCESS; }
};

/* ---- WaveRT stream ---- */
class CStream : public IMiniportWaveRTStream
{
  public:
    REFCOUNT_IMPL
    PPORTWAVERTSTREAM Port = NULL;
    PMDL Mdl = NULL;
    PUCHAR Va = NULL;
    ULONG Bytes = 0;
    KSSTATE State = KSSTATE_STOP;
    BOOLEAN Capture = FALSE;
    OP8_AUDIO_SHARED *Sh = NULL;
    ENDPOINT *Endpoint = NULL;

    virtual ~CStream()
    {
        if (Endpoint) {
            ReleaseBuffer(Stop());
            InterlockedExchange(&Endpoint->Open, 0);
        }
        if (Port)
            Port->Release();
    }

    BOOLEAN Stop()
    {
        InterlockedExchange(&Sh->State, 0);
        if (AudioCb)
            ExNotifyCallback(AudioCb, (PVOID)(ULONG_PTR)(Capture ? OP8_AUDIO_CAPTURE_STOP : OP8_AUDIO_STOP), Sh);
        for (ULONG i = 0; i < 100 && Sh->Streaming; i++) {
            LARGE_INTEGER t;
            t.QuadPart = -100000;
            KeDelayExecutionThread(KernelMode, FALSE, &t);
        }
        BOOLEAN stopped = Endpoint->Reclaim();
        SaveValue(Capture ? L"CapStopStreaming" : L"StopStreaming", stopped ? 0 : 1);
        return stopped;
    }

    VOID ReleaseBuffer(BOOLEAN stopped)
    {
        if (!Mdl)
            return;
        if (stopped) {
            Sh->Ring = NULL;
            Sh->RingBytes = 0;
            Port->UnmapAllocatedPages(Va, Mdl);
            Port->FreePagesFromMdl(Mdl);
        } else {
            Port->AddRef();
            Endpoint->HeldPort = Port;
            Endpoint->HeldMdl = Mdl;
            Endpoint->HeldVa = Va;
        }
        Mdl = NULL;
        Va = NULL;
        Bytes = 0;
    }

    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID *out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown) || IsEqualGUIDAligned(iid, IID_IMiniportWaveRTStream)) {
            *out = (IMiniportWaveRTStream *)this;
            AddRef();
            return STATUS_SUCCESS;
        }
        *out = NULL;
        return STATUS_INVALID_PARAMETER;
    }

    STDMETHODIMP_(NTSTATUS) SetFormat(PKSDATAFORMAT) { return STATUS_NOT_SUPPORTED; }

    STDMETHODIMP_(NTSTATUS) SetState(KSSTATE s)
    {
        SaveValue(Capture ? L"CapLastState" : L"LastState", (ULONG)s);
        if (s == KSSTATE_RUN && State != KSSTATE_RUN) {
            if (!Va)
                return STATUS_INVALID_DEVICE_STATE;
            if (!Endpoint->Reclaim())
                return STATUS_DEVICE_BUSY;
            Sh->Ring = Va;
            Sh->RingBytes = Bytes;
            Sh->ReadPos = 0;
            Sh->ReadTotal = 0;
            Sh->LastAdvance = KeQueryInterruptTime();
            Sh->Error = 0;
            InterlockedExchange(&Sh->State, 1);
            if (CallbackOpen())
                ExNotifyCallback(AudioCb, (PVOID)(ULONG_PTR)(Capture ? OP8_AUDIO_CAPTURE_RUN : OP8_AUDIO_RUN), Sh);
        } else if (s != KSSTATE_RUN && (State == KSSTATE_RUN || Sh->Streaming)) {
            if (!Stop()) {
                State = s;
                return STATUS_IO_TIMEOUT;
            }
        }
        if (s == KSSTATE_STOP) {
            Sh->ReadPos = 0;
            Sh->ReadTotal = 0;
        }
        /* Success acknowledges the local state. The callback returns no backend status. */
        State = s;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) GetPosition(PKSAUDIO_POSITION p)
    {
        ULONG pos = Sh && Bytes ? Sh->ReadPos % Bytes : 0;
        p->PlayOffset = pos;
        p->WriteOffset = pos;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS)
    AllocateAudioBuffer(ULONG req, PMDL *mdl, ULONG *actual, ULONG *offset, MEMORY_CACHING_TYPE *cache)
    {
        if (Mdl || !Endpoint->Reclaim())
            return STATUS_DEVICE_BUSY;
        ULONG n = req < 64 * 1920 ? 64 * 1920 : req; /* minimum 640 ms render or 1280 ms capture */
        n = (n + 1919) / 1920 * 1920;                /* whole periods: 10 ms of stereo, 20 ms of mono */
        PHYSICAL_ADDRESS lo, hi;
        lo.QuadPart = 0;
        hi.QuadPart = -1LL;
        Mdl = Port->AllocatePagesForMdl(hi, (SIZE_T)n);
        if (!Mdl)
            return STATUS_INSUFFICIENT_RESOURCES;
        Va = (PUCHAR)Port->MapAllocatedPages(Mdl, MmCached);
        if (!Va) {
            Port->FreePagesFromMdl(Mdl);
            Mdl = NULL;
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(Va, n);
        Bytes = n;
        *mdl = Mdl;
        *actual = n;
        *offset = 0;
        *cache = MmCached;
        SaveValue(L"RequestedBytes", req);
        SaveValue(L"RingBytes", n);
        UNREFERENCED_PARAMETER(lo);
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(VOID) FreeAudioBuffer(PMDL mdl, ULONG)
    {
        BOOLEAN stopped = Stop();
        State = KSSTATE_STOP;
        if (mdl == Mdl)
            ReleaseBuffer(stopped);
    }

    STDMETHODIMP_(VOID) GetHWLatency(KSRTAUDIO_HWLATENCY *l)
    {
        l->FifoSize = 8 * 1920;
        l->ChipsetDelay = 0;
        l->CodecDelay = 0;
    }

    STDMETHODIMP_(NTSTATUS) GetPositionRegister(KSRTAUDIO_HWREGISTER *) { return STATUS_NOT_SUPPORTED; }

    STDMETHODIMP_(NTSTATUS) GetClockRegister(KSRTAUDIO_HWREGISTER *) { return STATUS_NOT_SUPPORTED; }
};

/* ---- WaveRT miniport ---- */
class CWave : public IMiniportWaveRT
{
  public:
    REFCOUNT_IMPL
    BOOLEAN Capture = FALSE;
    virtual ~CWave() = default;

    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID *out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown) || IsEqualGUIDAligned(iid, IID_IMiniport) ||
            IsEqualGUIDAligned(iid, IID_IMiniportWaveRT)) {
            *out = (IMiniportWaveRT *)this;
            AddRef();
            return STATUS_SUCCESS;
        }
        *out = NULL;
        return STATUS_INVALID_PARAMETER;
    }

    STDMETHODIMP_(NTSTATUS) GetDescription(PPCFILTER_DESCRIPTOR *d)
    {
        *d = Capture ? &WaveInFilter : &WaveFilter;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID, PULONG)
    {
        return STATUS_NOT_IMPLEMENTED;
    }

    /* NewStream binds the port. The miniport needs no device resources. */
    STDMETHODIMP_(NTSTATUS) Init(PUNKNOWN, PRESOURCELIST, PPORTWAVERT) { return STATUS_SUCCESS; }

    STDMETHODIMP_(NTSTATUS)
    NewStream(PMINIPORTWAVERTSTREAM *out, PPORTWAVERTSTREAM port, ULONG pin, BOOLEAN capture, PKSDATAFORMAT fmt)
    {
        *out = NULL;
        if ((capture != 0) != (Capture != 0) || pin != (Capture ? 1u : 0u) || !fmt ||
            fmt->FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEX))
            return STATUS_INVALID_PARAMETER;
        WAVEFORMATEX *w = &((KSDATAFORMAT_WAVEFORMATEX *)fmt)->WaveFormatEx;
        SaveValue(Capture ? L"CapFormatChannels" : L"FormatChannels", w->nChannels);
        SaveValue(Capture ? L"CapFormatRate" : L"FormatRate", w->nSamplesPerSec);
        if (w->nChannels != (Capture ? 1 : 2) || w->nSamplesPerSec != 48000 || w->wBitsPerSample != 16)
            return STATUS_NO_MATCH;
        ENDPOINT *ep = Capture ? Record : Render;
        if (!ep || InterlockedCompareExchange(&ep->Open, 1, 0))
            return STATUS_DEVICE_BUSY;
        if (!ep->Reclaim()) {
            InterlockedExchange(&ep->Open, 0);
            return STATUS_DEVICE_BUSY;
        }
        CStream *s = new (TAG) CStream();
        if (!s) {
            InterlockedExchange(&ep->Open, 0);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        s->Port = port;
        port->AddRef();
        s->Capture = Capture;
        s->Endpoint = ep;
        s->Sh = &ep->Shared;
        *out = s;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) GetDeviceDescription(PDEVICE_DESCRIPTION d)
    {
        RtlZeroMemory(d, sizeof(*d));
        d->Master = TRUE;
        d->ScatterGather = TRUE;
        d->Dma32BitAddresses = TRUE;
        d->InterfaceType = PCIBus;
        d->MaximumLength = 0xFFFFFFFF;
        return STATUS_SUCCESS;
    }
};

/* ---- adapter ---- */
static NTSTATUS StartDevice(PDEVICE_OBJECT dev, PIRP irp, PRESOURCELIST res)
{
    PPORT topoPort = NULL, wavePort = NULL, micTopoPort = NULL, micPort = NULL;
    NTSTATUS s = STATUS_INSUFFICIENT_RESOURCES;
    BOOLEAN newRender = !Render, newRecord = !Record, newCallback = !AudioCb;
    CTopo *topo = new (TAG) CTopo();
    CWave *wave = new (TAG) CWave();
    CTopo *micTopo = new (TAG) CTopo();
    CWave *mic = new (TAG) CWave();
    if (!topo || !wave || !micTopo || !mic)
        goto done;
    micTopo->Desc = &TopoMicFilter;
    mic->Capture = TRUE;
    for (ULONG k = 0; k < 2; k++) {
        ENDPOINT **p = k ? &Record : &Render;
        if (*p)
            continue;
        *p = new (TAG) ENDPOINT();
        if (!*p)
            goto done;
        (*p)->Shared.Magic = OP8_AUDIO_MAGIC;
        (*p)->Shared.Size = sizeof(OP8_AUDIO_SHARED);
    }
    CallbackOpen();
    s = PcNewPort(&topoPort, CLSID_PortTopology);
    SaveValue(L"TopoPort", (ULONG)s);
    if (NT_SUCCESS(s)) {
        s = topoPort->Init(dev, irp, (PUNKNOWN)(IMiniportTopology *)topo, NULL, res);
        SaveValue(L"TopoInit", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = PcRegisterSubdevice(dev, L"Topology", topoPort);
        SaveValue(L"TopoRegister", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = PcNewPort(&wavePort, CLSID_PortWaveRT);
        SaveValue(L"WavePort", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = wavePort->Init(dev, irp, (PUNKNOWN)(IMiniportWaveRT *)wave, NULL, res);
        SaveValue(L"WaveInit", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = PcRegisterSubdevice(dev, L"Wave", wavePort);
        SaveValue(L"WaveRegister", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = PcRegisterPhysicalConnection(dev, wavePort, 1, topoPort, 0);
        SaveValue(L"Connect", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = PcNewPort(&micTopoPort, CLSID_PortTopology);
        SaveValue(L"MicTopoPort", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = micTopoPort->Init(dev, irp, (PUNKNOWN)(IMiniportTopology *)micTopo, NULL, res);
        SaveValue(L"MicTopoInit", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = PcRegisterSubdevice(dev, L"TopologyMic", micTopoPort);
        SaveValue(L"MicTopoRegister", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = PcNewPort(&micPort, CLSID_PortWaveRT);
        SaveValue(L"MicPort", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = micPort->Init(dev, irp, (PUNKNOWN)(IMiniportWaveRT *)mic, NULL, res);
        SaveValue(L"MicInit", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = PcRegisterSubdevice(dev, L"WaveIn", micPort);
        SaveValue(L"MicRegister", (ULONG)s);
    }
    if (NT_SUCCESS(s)) {
        s = PcRegisterPhysicalConnection(dev, micTopoPort, 1, micPort, 0);
        SaveValue(L"MicConnect", (ULONG)s);
    }
done:
    if (topo)
        topo->Release();
    if (wave)
        wave->Release();
    if (micTopo)
        micTopo->Release();
    if (mic)
        mic->Release();
    if (topoPort)
        topoPort->Release();
    if (wavePort)
        wavePort->Release();
    if (micTopoPort)
        micTopoPort->Release();
    if (micPort)
        micPort->Release();
    if (!NT_SUCCESS(s)) {
        if (newCallback && AudioCb) {
            ObDereferenceObject(AudioCb);
            AudioCb = NULL;
        }
        if (newRecord) {
            delete Record;
            Record = NULL;
        }
        if (newRender) {
            delete Render;
            Render = NULL;
        }
    }
    SaveValue(L"StartStatus", (ULONG)s);
    return s;
}

static NTSTATUS AddDevice(PDRIVER_OBJECT drv, PDEVICE_OBJECT pdo)
{
    return PcAddAdapterDevice(drv, pdo, (PCPFNSTARTDEVICE)StartDevice, 4, 0);
}

extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    if (reg->Length < sizeof(SvcKeyBuf)) {
        RtlCopyMemory(SvcKeyBuf, reg->Buffer, reg->Length);
        SvcKeyBuf[reg->Length / 2] = 0;
        SvcKeyStr.Buffer = SvcKeyBuf;
        SvcKeyStr.Length = reg->Length;
        SvcKeyStr.MaximumLength = sizeof(SvcKeyBuf);
        SvcKey = &SvcKeyStr;
    }
    NTSTATUS s = PcInitializeAdapterDriver(drv, reg, (PDRIVER_ADD_DEVICE)AddDevice);
    SaveValue(L"DriverEntry", (ULONG)s);
    return s;
}
