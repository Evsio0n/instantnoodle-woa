/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_sound.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md
 * and LICENSE-APSL-2.0.txt. */
/*
 * Route SID 0x1801 for both directions. Only EL1 assigns a context bank.
 * Map eight render pages at PA | (1 << 32), open ASM session 1 and route
 * stereo PCM to the tertiary MI2S COPP. Report route, map and COPP IDs.
 * See kona-audio.dtsi msm-audio-ion and OnePlus q6asm.c and q6adm.c.
 */
#include "op8adsp.h"
#include "adsp.h"
#include "aprlink.h"
#include "afe.h"
#include "stream.h"
#include "../common/op8route.h"

#define ASM_STREAM_CMD_OPEN_WRITE_V3     0x00010DB3u
#define ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2 0x00010D98u
#define PERIODS                          8
#define AUDIO_SID                        0x1801u

static ULONG AudSlot = ~0u;

static BOOLEAN RouteAudioCore(VOID)
{
    if (AudSlot != ~0u)
        return TRUE;
    volatile UCHAR *g = MapRegisters(SMMU_PHYS, 0x2000);
    if (!g)
        return FALSE;
    ULONG scr0 = ReadReg(g, 0), idr0 = ReadReg(g, 0x20), idr1 = ReadReg(g, 0x24);
    ULONG groups = idr0 & 0xff, banks = idr1 & 0xff, page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    if (idr0 == 0xffffffff || !(idr0 & 1u << 27) || (scr0 & 1u << 3) || !groups || groups > 128 || banks < 63) {
        LogPrint("smmu: unexpected scr0 %#lx idr0 %#lx idr1 %#lx\n", scr0, idr0, idr1);
        MmUnmapIoSpace((PVOID)g, 0x2000);
        return FALSE;
    }
    LONG slot = -1;
    for (LONG i = (LONG)groups - 1; i >= 0; i--) {
        ULONG smr = ReadReg(g, 0x800 + 4 * i);
        if (!(smr & 1u << 31)) {
            if (slot < 0)
                slot = i;
            continue;
        }
        ULONG id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
        if (((id ^ AUDIO_SID) & ~mask & 0x7fff) == 0) {
            LogPrint("smmu: slot %ld already matches 0x1801 (smr %#lx s2cr %#lx): left alone\n", i, smr,
                     ReadReg(g, 0xc00 + 4 * i));
            MmUnmapIoSpace((PVOID)g, 0x2000);
            return FALSE;
        }
    }
    MmUnmapIoSpace((PVOID)g, 0x2000);
    if (slot < 0)
        return FALSE;
    SIZE_T span = (SIZE_T)page * (2u << (idr1 >> 28 & 7)) * 2;
    volatile UCHAR *m = MapRegisters(SMMU_PHYS, span);
    if (!m)
        return FALSE;
    ULONG cb = 0;
    for (ULONG c = 62; c >= 57 && !cb; c--) {
        if (ReadReg(m, page + 4 * c) != 0)
            continue;
        BOOLEAN routed = FALSE;
        for (ULONG i = 0; i < groups && !routed; i++)
            routed = (ReadReg(m, 0x800 + 4 * i) & 1u << 31) && (ReadReg(m, 0xc00 + 4 * i) & 0x300ff) == c;
        if (!routed)
            cb = c;
    }
    if (!cb) {
        LogPrint("smmu: no free bank in 57..62\n");
        MmUnmapIoSpace((PVOID)m, span);
        return FALSE;
    }
    ULONG cbregs = page * (2u << (idr1 >> 28 & 7)) + page * cb;
    WriteReg(m, cbregs,
             2u << 22 | 1u << 20 | 0xfu << 16); /* SCTLR: M 0, bypass attributes Normal WB, inner shareable */
    WriteReg(m, page + 4 * cb, 1u << 16);       /* GR1 CBAR: S1 translate, S2 bypass */
    WriteReg(m, 0xc00 + 4 * slot, cb);
    WriteReg(m, 0x800 + 4 * slot, 1u << 31 | AUDIO_SID);
    __asm__ volatile("dsb sy; isb" ::: "memory");
    AudSlot = (ULONG)slot;
    LogPrint("smmu: stream 0x1801 -> slot %ld (smr %#lx s2cr %#lx) -> bank %lu (cbar %#lx sctlr %#lx fsr %#lx)\n", slot,
             ReadReg(m, 0x800 + 4 * slot), ReadReg(m, 0xc00 + 4 * slot), cb, ReadReg(m, page + 4 * cb),
             ReadReg(m, cbregs), ReadReg(m, cbregs + 0x58));
    SaveValue(L"AudioSlot", (ULONG)slot);
    SaveValue(L"AudioBank", cb);
    MmUnmapIoSpace((PVOID)m, span);
    return TRUE;
}

/* Op8El2Dxe StreamRoutes.c supplies the EL2 route. AudioRouteWhy records
   the result of the read-only check (zero if present). */
static BOOLEAN RouteAudioEl2(VOID)
{
    OP8_ROUTE_INFO r;
    BOOLEAN ok = Op8RouteEl2Verify(AUDIO_SID, &r);
    LogPrint(
        "[%6lu ms] smmu (EL2, verify only): stream %#x: %s (why %lu): SMR[%ld] %#lx S2CR %#lx type %ld bank %ld; %lu matching, "
        "%lu groups, %lu banks, sCR0 %#lx\n",
        ElapsedMs(), AUDIO_SID, Op8RouteWhy(r.Why), r.Why, (LONG)r.Slot, r.Smr, r.S2cr, (LONG)r.Type, (LONG)r.Bank,
        r.Matches, r.Groups, r.Banks, r.Scr0);
    SaveValue(L"AudioRouteWhy", r.Why);
    if (!ok) {
        LogPrint(
            "[%6lu ms] smmu (EL2): no firmware route for stream %#x (Op8El2Dxe --el2-dsp-streams bit 2): audio not started\n",
            ElapsedMs(), AUDIO_SID);
        LogFlush();
        return FALSE;
    }
    AudSlot = r.Slot;
    SaveValue(L"AudioSlot", AudSlot);
    SaveValue(L"AudioBank", r.Type == 0 ? r.Bank : 0); /* Direct bypass has no bank. */
    return TRUE;
}

BOOLEAN RouteAudio(VOID)
{
    if (AudSlot != ~0u)
        return TRUE;
    if (El2Path)
        return RouteAudioEl2();
    /* Serialize EL1 slot allocation with the other APPS SMMU users. */
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, L"\\BaseNamedObjects\\OP8SmmuRouteV1");
    HANDLE handle = NULL;
    PKEVENT gate = IoCreateSynchronizationEvent(&name, &handle);
    if (!gate || !handle) {
        LogPrint("smmu: route event unavailable\n");
        return FALSE;
    }
    LARGE_INTEGER timeout;
    timeout.QuadPart = -90LL * 10000000LL;
    NTSTATUS status = KeWaitForSingleObject(gate, Executive, KernelMode, FALSE, &timeout);
    if (status != STATUS_SUCCESS) {
        LogPrint("smmu: route event wait failed %#lx\n", status);
        ZwClose(handle);
        return FALSE;
    }
    BOOLEAN ok = RouteAudioCore();
    KeSetEvent(gate, IO_NO_INCREMENT, FALSE);
    ZwClose(handle);
    return ok;
}

PUCHAR Buf;
ULONG64 BufDsp;
ULONG MapHandle;
static ULONG64 BufPa;
static BOOLEAN Mapped, CoppOpen, StreamOpen;
static ULONG Copp;

BOOLEAN StreamOn(ULONG *st)
{
    if (!Buf) {
        PHYSICAL_ADDRESS lo, hi, bd = {0};
        lo.QuadPart = 0x80000000LL;
        hi.QuadPart = 0xF7FFFFFFLL;
        Buf = MmAllocateContiguousMemorySpecifyCache(PERIODS * 4096, lo, hi, bd, MmNonCached);
        if (!Buf) {
            LogPrint("stream: no buffer\n");
            return FALSE;
        }
        BufPa = (ULONG64)MmGetPhysicalAddress(Buf).QuadPart;
        BufDsp = BufPa | 1ull << 32;
    }
    RtlZeroMemory(Buf, PERIODS * 4096);
    LogPrint("[%6lu ms] stream: periods at pa %#llx, dsp %#llx\n", ElapsedMs(), BufPa, BufDsp);

    struct {
        USHORT pool, regions;
        ULONG property, low, high, size;
    } map = {3, 1, 0, (ULONG)BufDsp, (ULONG)(BufDsp >> 32), PERIODS * 4096};

    struct {
        USHORT flags, mode, ep1, ep2;
        ULONG topology;
        USHORT channels, bits;
        ULONG rate;
        UCHAR chmap[8];
    } open = {0, 1, PORT_TERT_MI2S_RX, 0xffff, 0x00010312u, 2, 24, 48000, {1, 2}};

    struct {
        ULONG flags;
        USHORT sink, bits;
        ULONG topology, format;
    } wr = {0, 0, 16, 0x00010C68u, 0x00010DA5u};

    struct {
        ULONG size;
        USHORT channels, bits;
        ULONG rate;
        USHORT is_signed, reserved;
        UCHAR chmap[8];
    } fmt = {20, 2, 16, 48000, 1, 0, {1, 2}};

    ULONG run[3] = {0, 0, 0};
    if (!AprCallEx(APR_SVC_ASM, 0, ASM_CMD_SHARED_MEM_MAP_REGIONS, &map, sizeof(map), ASM_CMDRSP_SHARED_MEM_MAP_REGIONS,
                   st))
        return FALSE;
    Mapped = TRUE;
    MapHandle = LastWords[0];
    SaveValue(L"MapHandle", MapHandle);
    LogPrint("[%6lu ms] stream: periods mapped, handle %#lx\n", ElapsedMs(), MapHandle);
    if (!AprCallEx(APR_SVC_ADM, PORT_TERT_MI2S_RX, ADM_CMD_DEVICE_OPEN_V5, &open, sizeof(open),
                   ADM_CMDRSP_DEVICE_OPEN_V5, st))
        return FALSE;
    if (LastWords[0]) {
        *st = LastWords[0];
        LogPrint("stream: ADM device open refused, status %#lx\n", LastWords[0]);
        return FALSE;
    }
    CoppOpen = TRUE;
    Copp = LastWords[1] & 0xffff;
    SaveValue(L"CoppId", Copp);
    LogPrint("[%6lu ms] stream: ADM path open, COPP %lu\n", ElapsedMs(), Copp);
    if (!AprCallEx(APR_SVC_ASM, STREAM_PORT, ASM_STREAM_CMD_OPEN_WRITE_V3, &wr, sizeof(wr), 0, st))
        return FALSE;
    StreamOpen = TRUE;

    struct {
        ULONG matrix, sessions;
        USHORT session, copps;
        USHORT copp[2];
    } route = {0, 1, 1, 1, {(USHORT)Copp, 0}};

    if (!AprCallEx(APR_SVC_ADM, 0, ADM_CMD_MATRIX_MAP_ROUTINGS_V5, &route, sizeof(route), 0, st))
        return FALSE;
    if (!AprCallEx(APR_SVC_ASM, STREAM_PORT, ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2, &fmt, sizeof(fmt), 0, st))
        return FALSE;
    if (!AprCallEx(APR_SVC_ASM, STREAM_PORT, ASM_SESSION_CMD_RUN_V2, run, sizeof(run), 0, st))
        return FALSE;
    LogPrint("[%6lu ms] stream: session 1 routed to COPP %lu and running\n", ElapsedMs(), Copp);
    return TRUE;
}

VOID StreamOff(VOID)
{
    ULONG st = 0, h = MapHandle;
    if (StreamOpen) {
        AprCallEx(APR_SVC_ASM, STREAM_PORT, ASM_STREAM_CMD_CLOSE, NULL, 0, 0, &st);
        StreamOpen = FALSE;
        LogPrint("stream: closed (%#lx)\n", st);
    }
    if (CoppOpen) {
        AprCallEx(APR_SVC_ADM, (USHORT)Copp, ADM_CMD_DEVICE_CLOSE_V5, NULL, 0, 0, &st);
        CoppOpen = FALSE;
        LogPrint("stream: COPP closed (%#lx)\n", st);
    }
    if (Mapped) {
        AprCallEx(APR_SVC_ASM, 0, ASM_CMD_SHARED_MEM_UNMAP_REGIONS, &h, sizeof(h), 0, &st);
        Mapped = FALSE;
        LogPrint("stream: unmapped (%#lx)\n", st);
    }
}
