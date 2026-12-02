// SPDX-License-Identifier: MIT
// IN2010 PortCls/WaveRT adapter for 48 kHz PCM stereo render and mono capture.
#include <initguid.h>
#include <portcls.h>
#include <ksmedia.h>
#include "op8audio_shared.h"

#define TAG 'oA8P'
extern "C" void __cdecl _purecall(void) { KeBugCheckEx(0x4F504155, 0, 0, 0, 0); }   /* 'OPAU' */
void *__cdecl operator new(size_t n) { return ExAllocatePool2(POOL_FLAG_NON_PAGED, n, TAG); }
void __cdecl operator delete(void *p) { if (p) ExFreePoolWithTag(p, TAG); }
void __cdecl operator delete(void *p, size_t) { if (p) ExFreePoolWithTag(p, TAG); }

/* ---- the one shared block and the callback object ---- */
static LONG DirectionClaim[2];
static PUNICODE_STRING SvcKey; static WCHAR SvcKeyBuf[256]; static UNICODE_STRING SvcKeyStr;
static VOID Note(PCWSTR name, ULONG v)
{
    if (SvcKey) RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, SvcKey->Buffer, name, REG_DWORD, &v, sizeof(v));
}
static NTSTATUS OpenCallback(PCALLBACK_OBJECT *object)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(OP8_AUDIO_CALLBACK);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    return ExCreateCallback(object, &attributes, TRUE, TRUE);
}

class StreamLock {
    KMUTEX *mutex;
public:
    explicit StreamLock(KMUTEX *m) : mutex(m) { KeWaitForSingleObject(mutex, Executive, KernelMode, FALSE, NULL); }
    ~StreamLock() { KeReleaseMutex(mutex, FALSE); }
};

/* ---- descriptors ---- */
static KSDATARANGE_AUDIO RangeStream[] = { {
    { sizeof(KSDATARANGE_AUDIO), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
      STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) }, 2, 16, 16, 48000, 48000 } };
static PKSDATARANGE RangeStreamPtrs[] = { PKSDATARANGE(&RangeStream[0]) };
static KSDATARANGE RangeBridge[] = { { sizeof(KSDATARANGE), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG), STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE) } };
static PKSDATARANGE RangeBridgePtrs[] = { &RangeBridge[0] };

static PCPIN_DESCRIPTOR WavePins[] = {
    { 1, 1, 0, NULL, { 0, NULL, 0, NULL, 1, RangeStreamPtrs, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } },
};
static PCCONNECTION_DESCRIPTOR WaveConnections[] = { { PCFILTER_NODE, 0, PCFILTER_NODE, 1 } };
static PCFILTER_DESCRIPTOR WaveFilter = { 0, NULL, sizeof(PCPIN_DESCRIPTOR), 2, WavePins, sizeof(PCNODE_DESCRIPTOR), 0, NULL,
                                          1, WaveConnections, 0, NULL };

static PCPIN_DESCRIPTOR TopoPins[] = {
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_SPEAKER, NULL, 0 } },
};
static PCCONNECTION_DESCRIPTOR TopoConnections[] = { { PCFILTER_NODE, 0, PCFILTER_NODE, 1 } };
static PCFILTER_DESCRIPTOR TopoFilter = { 0, NULL, sizeof(PCPIN_DESCRIPTOR), 2, TopoPins, sizeof(PCNODE_DESCRIPTOR), 0, NULL,
                                          1, TopoConnections, 0, NULL };

/* capture: the main microphone, 48 kHz 16-bit mono */
static KSDATARANGE_AUDIO RangeCap[] = { {
    { sizeof(KSDATARANGE_AUDIO), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
      STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) }, 1, 16, 16, 48000, 48000 } };
static PKSDATARANGE RangeCapPtrs[] = { PKSDATARANGE(&RangeCap[0]) };
static PCPIN_DESCRIPTOR WaveInPins[] = {
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } },
    { 1, 1, 0, NULL, { 0, NULL, 0, NULL, 1, RangeCapPtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, NULL, 0 } },
};
static PCCONNECTION_DESCRIPTOR WaveInConnections[] = { { PCFILTER_NODE, 0, PCFILTER_NODE, 1 } };
static PCFILTER_DESCRIPTOR WaveInFilter = { 0, NULL, sizeof(PCPIN_DESCRIPTOR), 2, WaveInPins, sizeof(PCNODE_DESCRIPTOR), 0, NULL,
                                            1, WaveInConnections, 0, NULL };
static PCPIN_DESCRIPTOR TopoMicPins[] = {
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_MICROPHONE, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, RangeBridgePtrs, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } },
};
static PCFILTER_DESCRIPTOR TopoMicFilter = { 0, NULL, sizeof(PCPIN_DESCRIPTOR), 2, TopoMicPins, sizeof(PCNODE_DESCRIPTOR), 0, NULL,
                                             1, TopoConnections, 0, NULL };

/* ---- a small IUnknown base ---- */
#define REFCOUNT_IMPL                                                                                       \
    LONG Ref = 1;                                                                                           \
    STDMETHODIMP_(ULONG) AddRef() { return (ULONG)InterlockedIncrement(&Ref); }                             \
    STDMETHODIMP_(ULONG) Release() { LONG r = InterlockedDecrement(&Ref); if (!r) delete this; return (ULONG)r; }

/* ---- topology miniport ---- */
class CTopo : public IMiniportTopology {
public:
    REFCOUNT_IMPL
    PPCFILTER_DESCRIPTOR Desc = &TopoFilter;
    virtual ~CTopo() {}
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID *out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown) || IsEqualGUIDAligned(iid, IID_IMiniport) || IsEqualGUIDAligned(iid, IID_IMiniportTopology)) {
            *out = (IMiniportTopology *)this; AddRef(); return STATUS_SUCCESS;
        }
        *out = NULL; return STATUS_INVALID_PARAMETER;
    }
    STDMETHODIMP_(NTSTATUS) GetDescription(PPCFILTER_DESCRIPTOR *d) { *d = Desc; return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID, PULONG) { return STATUS_NOT_IMPLEMENTED; }
    STDMETHODIMP_(NTSTATUS) Init(PUNKNOWN, PRESOURCELIST, PPORTTOPOLOGY) { return STATUS_SUCCESS; }
};

/* ---- WaveRT stream ---- */
class CStream : public IMiniportWaveRTStream {
public:
    REFCOUNT_IMPL
    PPORTWAVERTSTREAM Port = NULL; PMDL Mdl = NULL; PUCHAR Va = NULL; ULONG Bytes = 0; KSSTATE State = KSSTATE_STOP;
    BOOLEAN Capture = FALSE;
    OP8_AUDIO_SHARED Shared{};
    PCALLBACK_OBJECT AudioCb = NULL;
    KMUTEX Mutex;
    CStream() { KeInitializeMutex(&Mutex, 0); Shared.Magic = OP8_AUDIO_MAGIC; Shared.Size = sizeof(Shared); }
    virtual ~CStream()
    {
        PAGED_CODE();
        Stop();
        if (Va && Mdl) Port->UnmapAllocatedPages(Va, Mdl);
        if (Mdl) Port->FreePagesFromMdl(Mdl);
        if (AudioCb) ObDereferenceObject(AudioCb);
        if (Port) Port->Release();
        InterlockedExchange(&DirectionClaim[Capture], 0);
    }
    VOID Stop()
    {
        if (!InterlockedExchange(&Shared.State, 0)) return;
        ExNotifyCallback(AudioCb, (PVOID)(ULONG_PTR)(Capture ? OP8_AUDIO_CAPTURE_STOP : OP8_AUDIO_STOP), &Shared);
        // A matching v2 recipient has synchronously detached and drained this ring.
        Shared.Ring = NULL;
        Shared.RingBytes = 0;
    }
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID *out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown) || IsEqualGUIDAligned(iid, IID_IMiniportWaveRTStream)) {
            *out = (IMiniportWaveRTStream *)this; AddRef(); return STATUS_SUCCESS;
        }
        *out = NULL; return STATUS_INVALID_PARAMETER;
    }
    STDMETHODIMP_(NTSTATUS) SetFormat(PKSDATAFORMAT) { return STATUS_NOT_SUPPORTED; }
    STDMETHODIMP_(NTSTATUS) SetState(KSSTATE s)
    {
        PAGED_CODE();
        StreamLock guard(&Mutex);
        Note(Capture ? L"CapLastState" : L"LastState", (ULONG)s);
        if (s == KSSTATE_RUN && State != KSSTATE_RUN) {
            if (!Va || !AudioCb) return STATUS_DEVICE_NOT_READY;
            Shared.Ring = Va;
            Shared.RingBytes = Bytes;
            Shared.ReadPos = 0;
            Shared.ReadTotal = 0;
            Shared.LastAdvance = KeQueryInterruptTime();
            Shared.Error = 0;
            InterlockedExchange(&Shared.Accepted, 0);
            InterlockedExchange(&Shared.State, 1);
            ExNotifyCallback(AudioCb, (PVOID)(ULONG_PTR)(Capture ? OP8_AUDIO_CAPTURE_RUN : OP8_AUDIO_RUN), &Shared);
            if (!InterlockedCompareExchange(&Shared.Accepted, 0, 0)) {
                Stop();
                return STATUS_DEVICE_NOT_READY;
            }
        } else if (s != KSSTATE_RUN && State == KSSTATE_RUN) {
            Stop();
        }
        if (s == KSSTATE_STOP) { Shared.ReadPos = 0; Shared.ReadTotal = 0; }
        State = s;
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(NTSTATUS) GetPosition(PKSAUDIO_POSITION p)
    {
        ULONG size = ReadULongNoFence(&Bytes);
        ULONG pos = size ? Shared.ReadPos % size : 0;
        p->PlayOffset = pos; p->WriteOffset = pos;
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(NTSTATUS) AllocateAudioBuffer(ULONG req, PMDL *mdl, ULONG *actual, ULONG *offset, MEMORY_CACHING_TYPE *cache)
    {
        PAGED_CODE();
        StreamLock guard(&Mutex);
        if (Mdl) return STATUS_INVALID_DEVICE_STATE;
        constexpr ULONG period = 1920;
        constexpr ULONG maxRingBytes = 8 * 1024 * 1024;
        if (!req || req > maxRingBytes - (period - 1)) return STATUS_INVALID_PARAMETER;
        ULONG n = max(req, 64u * period);
        n = (n + period - 1) / period * period;
        PHYSICAL_ADDRESS hi; hi.QuadPart = -1LL;
        Mdl = Port->AllocatePagesForMdl(hi, n);
        if (!Mdl) return STATUS_INSUFFICIENT_RESOURCES;
        if (MmGetMdlByteCount(Mdl) < n) {
            Port->FreePagesFromMdl(Mdl); Mdl = NULL;
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        Va = (PUCHAR)Port->MapAllocatedPages(Mdl, MmCached);
        if (!Va) { Port->FreePagesFromMdl(Mdl); Mdl = NULL; return STATUS_INSUFFICIENT_RESOURCES; }
        RtlZeroMemory(Va, n);
        WriteULongNoFence(&Bytes, n);
        *mdl = Mdl; *actual = n; *offset = 0; *cache = MmCached;
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(VOID) FreeAudioBuffer(PMDL mdl, ULONG)
    {
        PAGED_CODE();
        StreamLock guard(&Mutex);
        if (!mdl || mdl != Mdl) return;
        Stop();
        State = KSSTATE_STOP;
        if (Va) Port->UnmapAllocatedPages(Va, Mdl);
        Port->FreePagesFromMdl(Mdl);
        Mdl = NULL; Va = NULL;
        WriteULongNoFence(&Bytes, 0);
    }
    STDMETHODIMP_(VOID) GetHWLatency(KSRTAUDIO_HWLATENCY *l) { l->FifoSize = 8 * 1920; l->ChipsetDelay = 0; l->CodecDelay = 0; }
    STDMETHODIMP_(NTSTATUS) GetPositionRegister(KSRTAUDIO_HWREGISTER *) { return STATUS_NOT_SUPPORTED; }
    STDMETHODIMP_(NTSTATUS) GetClockRegister(KSRTAUDIO_HWREGISTER *) { return STATUS_NOT_SUPPORTED; }
};

/* ---- WaveRT miniport ---- */
class CWave : public IMiniportWaveRT {
public:
    REFCOUNT_IMPL
    BOOLEAN Capture = FALSE;
    virtual ~CWave() {}
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID *out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown) || IsEqualGUIDAligned(iid, IID_IMiniport) || IsEqualGUIDAligned(iid, IID_IMiniportWaveRT)) {
            *out = (IMiniportWaveRT *)this; AddRef(); return STATUS_SUCCESS;
        }
        *out = NULL; return STATUS_INVALID_PARAMETER;
    }
    STDMETHODIMP_(NTSTATUS) GetDescription(PPCFILTER_DESCRIPTOR *d) { *d = Capture ? &WaveInFilter : &WaveFilter; return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID, PULONG) { return STATUS_NOT_IMPLEMENTED; }
    STDMETHODIMP_(NTSTATUS) Init(PUNKNOWN, PRESOURCELIST, PPORTWAVERT) { return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) NewStream(PMINIPORTWAVERTSTREAM *out, PPORTWAVERTSTREAM port, ULONG pin, BOOLEAN capture, PKSDATAFORMAT fmt)
    {
        *out = NULL;
        if ((capture != 0) != (Capture != 0) || pin != (Capture ? 1u : 0u) || !fmt || fmt->FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEX))
            return STATUS_INVALID_PARAMETER;
        WAVEFORMATEX *w = &((KSDATAFORMAT_WAVEFORMATEX *)fmt)->WaveFormatEx;
        Note(Capture ? L"CapFormatChannels" : L"FormatChannels", w->nChannels); Note(Capture ? L"CapFormatRate" : L"FormatRate", w->nSamplesPerSec);
        if (w->nChannels != (Capture ? 1 : 2) || w->nSamplesPerSec != 48000 || w->wBitsPerSample != 16) return STATUS_NO_MATCH;
        if (InterlockedCompareExchange(&DirectionClaim[Capture], 1, 0)) return STATUS_DEVICE_BUSY;
        CStream *s = new CStream();
        if (!s) {
            InterlockedExchange(&DirectionClaim[Capture], 0);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        s->Capture = Capture;
        NTSTATUS status = OpenCallback(&s->AudioCb);
        if (!NT_SUCCESS(status)) { s->Release(); return status; }
        s->Port = port;
        port->AddRef();
        *out = s;
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(NTSTATUS) GetDeviceDescription(PDEVICE_DESCRIPTION d)
    {
        RtlZeroMemory(d, sizeof(*d));
        d->Master = TRUE; d->ScatterGather = TRUE; d->Dma32BitAddresses = TRUE; d->InterfaceType = PCIBus; d->MaximumLength = 0xFFFFFFFF;
        return STATUS_SUCCESS;
    }
};

/* ---- adapter ---- */
static NTSTATUS StartDevice(PDEVICE_OBJECT dev, PIRP irp, PRESOURCELIST res)
{
    PPORT topoPort = NULL, wavePort = NULL, micTopoPort = NULL, micPort = NULL; NTSTATUS s;
    CTopo *topo = new CTopo(); CWave *wave = new CWave(); CTopo *micTopo = new CTopo(); CWave *mic = new CWave();
    if (!topo || !wave || !micTopo || !mic) {
        if (topo) topo->Release();
        if (wave) wave->Release();
        if (micTopo) micTopo->Release();
        if (mic) mic->Release();
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    micTopo->Desc = &TopoMicFilter; mic->Capture = TRUE;
    s = PcNewPort(&topoPort, CLSID_PortTopology); Note(L"TopoPort", (ULONG)s);
    if (NT_SUCCESS(s)) { s = topoPort->Init(dev, irp, (PUNKNOWN)(IMiniportTopology *)topo, NULL, res); Note(L"TopoInit", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = PcRegisterSubdevice(dev, L"Topology", topoPort); Note(L"TopoRegister", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = PcNewPort(&wavePort, CLSID_PortWaveRT); Note(L"WavePort", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = wavePort->Init(dev, irp, (PUNKNOWN)(IMiniportWaveRT *)wave, NULL, res); Note(L"WaveInit", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = PcRegisterSubdevice(dev, L"Wave", wavePort); Note(L"WaveRegister", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = PcRegisterPhysicalConnection(dev, wavePort, 1, topoPort, 0); Note(L"Connect", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = PcNewPort(&micTopoPort, CLSID_PortTopology); Note(L"MicTopoPort", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = micTopoPort->Init(dev, irp, (PUNKNOWN)(IMiniportTopology *)micTopo, NULL, res); Note(L"MicTopoInit", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = PcRegisterSubdevice(dev, L"TopologyMic", micTopoPort); Note(L"MicTopoRegister", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = PcNewPort(&micPort, CLSID_PortWaveRT); Note(L"MicPort", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = micPort->Init(dev, irp, (PUNKNOWN)(IMiniportWaveRT *)mic, NULL, res); Note(L"MicInit", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = PcRegisterSubdevice(dev, L"WaveIn", micPort); Note(L"MicRegister", (ULONG)s); }
    if (NT_SUCCESS(s)) { s = PcRegisterPhysicalConnection(dev, micTopoPort, 1, micPort, 0); Note(L"MicConnect", (ULONG)s); }
    topo->Release(); wave->Release(); micTopo->Release(); mic->Release();
    if (topoPort) topoPort->Release();
    if (wavePort) wavePort->Release();
    if (micTopoPort) micTopoPort->Release();
    if (micPort) micPort->Release();
    Note(L"StartStatus", (ULONG)s);
    return s;
}
static NTSTATUS AddDevice(PDRIVER_OBJECT drv, PDEVICE_OBJECT pdo)
{
    return PcAddAdapterDevice(drv, pdo, (PCPFNSTARTDEVICE)StartDevice, 4, 0);
}
extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    if (reg->Length < sizeof(SvcKeyBuf)) {
        RtlCopyMemory(SvcKeyBuf, reg->Buffer, reg->Length); SvcKeyBuf[reg->Length / 2] = 0;
        SvcKeyStr.Buffer = SvcKeyBuf; SvcKeyStr.Length = reg->Length; SvcKeyStr.MaximumLength = sizeof(SvcKeyBuf); SvcKey = &SvcKeyStr;
    }
    NTSTATUS s = PcInitializeAdapterDriver(drv, reg, (PDRIVER_ADD_DEVICE)AddDevice);
    Note(L"DriverEntry", (ULONG)s);
    return s;
}
