/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_sound.c). Modified 2026-12-02 to 2026-12-11; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/* op8adsp Cmd 4: a limited test tone on the speakers, XNU hk_sound.c's stream (OnePlus kernel q6asm.c / q6adm.c layouts).
     DMA: the ADSP reads our periods through apps-SMMU stream 0x1801 (kona-audio.dtsi msm-audio-ion, sid mask 0xf); a free
          bank in 57..62 emulates bypass (op8slpi route.inc), so the DSP's address is PA | 1 << 32 (the stream's low bits,
          as msm_audio_ion adds them); 8 periods of 10 ms (480 frames, 16-bit stereo) in 8 pages below 0xF8000000.
     ASM: shared memory map (4K pool) -> ADM device open v5 (playback, port 0x1004, topology 0x10312 none, 2 ch, 24 bit,
          48 kHz) -> ASM stream 1.1 open write v3 (16-bit PCM, topology 0x10c68 none) -> matrix route session 1 -> COPP ->
          media format (2 ch 16 bit 48 kHz, FL FR) -> run; writes carry token 0x80000000 | period, WRITE_DONE returns it.
     The tone: 1 kHz, ToneDb under full scale (default 24, never less than 12), ToneMs per side (default 1500): silence
          300 ms (the amplifiers start in it), the left channel (0x34, earpiece), silence 400 ms, the right (0x35, bottom),
          silence 300 ms. ToneMask 1 left only, 2 right only, 3 both. Amps stopped and held in reset afterwards.
   Registry results: PlayStep, WriteDone, WriteErr, Underflows, CoppId, MapHandle, AmpsOn. */
#define APR_SVC_ASM                       7
#define APR_SVC_ADM                       8
#define ADM_CMD_DEVICE_OPEN_V5            0x00010326u
#define ADM_CMDRSP_DEVICE_OPEN_V5         0x00010329u
#define ADM_CMD_DEVICE_CLOSE_V5           0x00010327u
#define ADM_CMD_MATRIX_MAP_ROUTINGS_V5    0x00010325u
#define ASM_CMD_SHARED_MEM_MAP_REGIONS    0x00010D92u
#define ASM_CMDRSP_SHARED_MEM_MAP_REGIONS 0x00010D93u
#define ASM_CMD_SHARED_MEM_UNMAP_REGIONS  0x00010D94u
#define ASM_STREAM_CMD_OPEN_WRITE_V3      0x00010DB3u
#define ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2  0x00010D98u
#define ASM_SESSION_CMD_RUN_V2            0x00010DAAu
#define ASM_DATA_CMD_WRITE_V2             0x00010DABu
#define ASM_STREAM_CMD_CLOSE              0x00010BCDu
#define STREAM_PORT                       0x0101u
#define WRITE_TOKEN                       0x80000000u
#define PERIODS                           8
#define PERIOD_FRAMES                     480
#define PERIOD_BYTES                      (PERIOD_FRAMES * 4)
#define AUDIO_SID                         0x1801u

static ULONG AudSlot = ~0u, AudBank;
static BOOLEAN RouteAudioCore(VOID)
{
    if (AudSlot != ~0u) return TRUE;
    volatile UCHAR *g = MapRw(SMMU_PHYS, 0x2000);
    if (!g) return FALSE;
    ULONG scr0 = Rd(g, 0), idr0 = Rd(g, 0x20), idr1 = Rd(g, 0x24);
    ULONG groups = idr0 & 0xff, banks = idr1 & 0xff, page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    if (idr0 == 0xffffffff || !(idr0 & 1u << 27) || (scr0 & 1u << 3) || !groups || groups > 128 || banks < 63) {
        Say("smmu: unexpected scr0 %#lx idr0 %#lx idr1 %#lx\n", scr0, idr0, idr1); MmUnmapIoSpace((PVOID)g, 0x2000); return FALSE;
    }
    LONG slot = -1;
    for (LONG i = (LONG)groups - 1; i >= 0; i--) {
        ULONG smr = Rd(g, 0x800 + 4 * i);
        if (!(smr & 1u << 31)) { if (slot < 0) slot = i; continue; }
        ULONG id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
        if (((id ^ AUDIO_SID) & ~mask & 0x7fff) == 0) {
            Say("smmu: slot %ld already matches 0x1801 (smr %#lx s2cr %#lx): left alone\n", i, smr, Rd(g, 0xc00 + 4 * i));
            MmUnmapIoSpace((PVOID)g, 0x2000); return FALSE;
        }
    }
    MmUnmapIoSpace((PVOID)g, 0x2000);
    if (slot < 0) return FALSE;
    SIZE_T span = (SIZE_T)page * (2u << (idr1 >> 28 & 7)) * 2;
    volatile UCHAR *m = MapRw(SMMU_PHYS, span);
    if (!m) return FALSE;
    ULONG cb = 0;
    for (ULONG c = 62; c >= 57 && !cb; c--) {
        if (Rd(m, page + 4 * c) != 0) continue;
        BOOLEAN routed = FALSE;
        for (ULONG i = 0; i < groups && !routed; i++) routed = (Rd(m, 0x800 + 4 * i) & 1u << 31) && (Rd(m, 0xc00 + 4 * i) & 0x300ff) == c;
        if (!routed) cb = c;
    }
    if (!cb) { Say("smmu: no free bank in 57..62\n"); MmUnmapIoSpace((PVOID)m, span); return FALSE; }
    ULONG cbregs = page * (2u << (idr1 >> 28 & 7)) + page * cb;
    Wr(m, cbregs, 2u << 22 | 1u << 20 | 0xfu << 16);   /* SCTLR: M 0, bypass attributes Normal WB, inner shareable */
    Wr(m, page + 4 * cb, 1u << 16);                     /* GR1 CBAR: S1 translate, S2 bypass */
    Wr(m, 0xc00 + 4 * slot, cb);
    Wr(m, 0x800 + 4 * slot, 1u << 31 | AUDIO_SID);
    __asm__ volatile("dsb sy; isb" ::: "memory");
    AudSlot = (ULONG)slot; AudBank = cb;
    Say("smmu: stream 0x1801 -> slot %ld (smr %#lx s2cr %#lx) -> bank %lu (cbar %#lx sctlr %#lx fsr %#lx)\n", slot,
        Rd(m, 0x800 + 4 * slot), Rd(m, 0xc00 + 4 * slot), cb, Rd(m, page + 4 * cb), Rd(m, cbregs), Rd(m, cbregs + 0x58));
    Put(L"AudioSlot", (ULONG)slot); Put(L"AudioBank", cb);
    MmUnmapIoSpace((PVOID)m, span);
    return TRUE;
}
/* iteration 37 (12-11), EL2 only (El2Path, adsp.inc; plan "SMMU routes, one owner per layer"): at EL2
   the route of stream 0x1801 is built by the firmware (Mu Op8Pkg Op8El2Dxe StreamRoutes.c, --el2-dsp-streams bit 2,
   generated from the phone's device tree, /soc/qcom,msm-audio-apr/qcom,msm-audio-ion) on its bypass bank, and this
   driver only checks that it exists with the shared helper ../common/op8route.h (register reads only): no SMMU write,
   no OP8SmmuRouteV1 gate (nothing is assigned here). In iteration 36 RouteAudio went through RouteAudioCore at EL2 and
   stopped at its "groups > 128" check (NUMSMRG 150 at EL2): RingErr 2. The answer is logged and the log flushed when
   the route is missing; AudSlot / AudBank take the firmware's SMR and bank (AudioFaults reads that bank's fault
   registers, reads only), REG_DWORD AudioRouteWhy = Op8RouteEl2Verify's reason (0 = present). At EL1 this is never
   called and RouteAudio below is as before. */
static BOOLEAN RouteAudioEl2(VOID)
{
    OP8_ROUTE_INFO r;
    BOOLEAN ok = Op8RouteEl2Verify(AUDIO_SID, &r);
    Say("[%6lu ms] smmu (EL2, verify only): stream %#x: %s (why %lu): SMR[%ld] %#lx S2CR %#lx type %ld bank %ld; %lu matching, "
        "%lu groups, %lu banks, sCR0 %#lx\n", Ms(), AUDIO_SID, Op8RouteWhy(r.Why), r.Why, (LONG)r.Slot, r.Smr, r.S2cr,
        (LONG)r.Type, (LONG)r.Bank, r.Matches, r.Groups, r.Banks, r.Scr0);
    Put(L"AudioRouteWhy", r.Why);
    if (!ok) {
        Say("[%6lu ms] smmu (EL2): no firmware route for stream %#x (Op8El2Dxe --el2-dsp-streams bit 2): audio not started\n", Ms(), AUDIO_SID);
        LogFlush();
        return FALSE;
    }
    AudSlot = r.Slot; AudBank = r.Type == 0 ? r.Bank : 0;   /* bypass type: no bank of its own (AudioFaults then shows bank 0) */
    Put(L"AudioSlot", AudSlot); Put(L"AudioBank", AudBank);
    return TRUE;
}
static BOOLEAN RouteAudio(VOID)
{
    if (AudSlot != ~0u) return TRUE;
    if (El2Path) return RouteAudioEl2();   /* iteration 37: EL2 only, the firmware's route is checked, never written */
    /* The USB and SLPI boot workers use Global\OP8SmmuRouteV1 while they
       scan and assign the same apps-SMMU slots. This event is the documented
       kernel-side name for that auto-reset user-mode event. */
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, L"\\BaseNamedObjects\\OP8SmmuRouteV1");
    HANDLE handle = NULL;
    PKEVENT gate = IoCreateSynchronizationEvent(&name, &handle);
    if (!gate || !handle) { Say("smmu: route event unavailable\n"); return FALSE; }
    LARGE_INTEGER timeout; timeout.QuadPart = -90LL * 10000000LL;
    NTSTATUS status = KeWaitForSingleObject(gate, Executive, KernelMode, FALSE, &timeout);
    if (status != STATUS_SUCCESS) {
        Say("smmu: route event wait failed %#lx\n", status);
        ZwClose(handle);
        return FALSE;
    }
    BOOLEAN ok = RouteAudioCore();
    KeSetEvent(gate, IO_NO_INCREMENT, FALSE);
    ZwClose(handle);
    return ok;
}
static VOID AudioFaults(PCSTR when)
{
    if (AudSlot == ~0u) return;
    volatile UCHAR *g = MapRw(SMMU_PHYS, 0x1000);
    if (!g) return;
    ULONG idr1 = Rd(g, 0x24), page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    ULONG off = page * (2u << (idr1 >> 28 & 7)) + page * AudBank;
    MmUnmapIoSpace((PVOID)g, 0x1000);
    volatile UCHAR *c = MapRw(SMMU_PHYS + off, 0x1000);
    volatile UCHAR *gg = MapRw(SMMU_PHYS, 0x1000);
    if (c && gg) Say("[%6lu ms] smmu %s: bank %lu fsr %#lx far %#lx%08lx fsynr0 %#lx; sGFSR %#lx sGFSYNR1 %#lx\n", Ms(), when, AudBank,
                     Rd(c, 0x58), Rd(c, 0x64), Rd(c, 0x60), Rd(c, 0x68), Rd(gg, 0x48), Rd(gg, 0x54));
    if (c) MmUnmapIoSpace((PVOID)c, 0x1000);
    if (gg) MmUnmapIoSpace((PVOID)gg, 0x1000);
}

static PUCHAR Buf; static ULONG64 BufPa, BufDsp;
static BOOLEAN Mapped, CoppOpen, StreamOpen; static ULONG MapHandle, Copp;
static BOOLEAN StreamOn(ULONG *st)
{
    if (!Buf) {
        PHYSICAL_ADDRESS lo, hi, bd = {0}; lo.QuadPart = 0x80000000LL; hi.QuadPart = 0xF7FFFFFFLL;
        Buf = MmAllocateContiguousMemorySpecifyCache(PERIODS * 4096, lo, hi, bd, MmNonCached);
        if (!Buf) { Say("stream: no buffer\n"); return FALSE; }
        BufPa = (ULONG64)MmGetPhysicalAddress(Buf).QuadPart; BufDsp = BufPa | 1ull << 32;
    }
    RtlZeroMemory(Buf, PERIODS * 4096);
    Say("[%6lu ms] stream: periods at pa %#llx, dsp %#llx\n", Ms(), BufPa, BufDsp);
    struct { USHORT pool, regions; ULONG property, low, high, size; } map = { 3, 1, 0, (ULONG)BufDsp, (ULONG)(BufDsp >> 32), PERIODS * 4096 };
    struct { USHORT flags, mode, ep1, ep2; ULONG topology; USHORT channels, bits; ULONG rate; UCHAR chmap[8]; } open =
        { 0, 1, PORT_TERT_MI2S_RX, 0xffff, 0x00010312u, 2, 24, 48000, { 1, 2 } };
    struct { ULONG flags; USHORT sink, bits; ULONG topology, format; } wr = { 0, 0, 16, 0x00010C68u, 0x00010DA5u };
    struct { ULONG size; USHORT channels, bits; ULONG rate; USHORT is_signed, reserved; UCHAR chmap[8]; } fmt = { 20, 2, 16, 48000, 1, 0, { 1, 2 } };
    ULONG run[3] = { 0, 0, 0 };
    if (!AprCallEx(APR_SVC_ASM, 0, ASM_CMD_SHARED_MEM_MAP_REGIONS, &map, sizeof(map), ASM_CMDRSP_SHARED_MEM_MAP_REGIONS, st)) return FALSE;
    Mapped = TRUE; MapHandle = LastWords[0]; Put(L"MapHandle", MapHandle);
    Say("[%6lu ms] stream: periods mapped, handle %#lx\n", Ms(), MapHandle);
    if (!AprCallEx(APR_SVC_ADM, PORT_TERT_MI2S_RX, ADM_CMD_DEVICE_OPEN_V5, &open, sizeof(open), ADM_CMDRSP_DEVICE_OPEN_V5, st)) return FALSE;
    if (LastWords[0]) { *st = LastWords[0]; Say("stream: ADM device open refused, status %#lx\n", LastWords[0]); return FALSE; }
    CoppOpen = TRUE; Copp = LastWords[1] & 0xffff; Put(L"CoppId", Copp);
    Say("[%6lu ms] stream: ADM path open, COPP %lu\n", Ms(), Copp);
    if (!AprCallEx(APR_SVC_ASM, STREAM_PORT, ASM_STREAM_CMD_OPEN_WRITE_V3, &wr, sizeof(wr), 0, st)) return FALSE;
    StreamOpen = TRUE;
    struct { ULONG matrix, sessions; USHORT session, copps; USHORT copp[2]; } route = { 0, 1, 1, 1, { (USHORT)Copp, 0 } };
    if (!AprCallEx(APR_SVC_ADM, 0, ADM_CMD_MATRIX_MAP_ROUTINGS_V5, &route, sizeof(route), 0, st)) return FALSE;
    if (!AprCallEx(APR_SVC_ASM, STREAM_PORT, ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2, &fmt, sizeof(fmt), 0, st)) return FALSE;
    if (!AprCallEx(APR_SVC_ASM, STREAM_PORT, ASM_SESSION_CMD_RUN_V2, run, sizeof(run), 0, st)) return FALSE;
    Say("[%6lu ms] stream: session 1 routed to COPP %lu and running\n", Ms(), Copp);
    return TRUE;
}
static VOID StreamOff(VOID)
{
    ULONG st = 0, h = MapHandle;
    if (StreamOpen) { AprCallEx(APR_SVC_ASM, STREAM_PORT, ASM_STREAM_CMD_CLOSE, NULL, 0, 0, &st); StreamOpen = FALSE; Say("stream: closed (%#lx)\n", st); }
    if (CoppOpen) { AprCallEx(APR_SVC_ADM, (USHORT)Copp, ADM_CMD_DEVICE_CLOSE_V5, NULL, 0, 0, &st); CoppOpen = FALSE; Say("stream: COPP closed (%#lx)\n", st); }
    if (Mapped) { AprCallEx(APR_SVC_ASM, 0, ASM_CMD_SHARED_MEM_UNMAP_REGIONS, &h, sizeof(h), 0, &st); Mapped = FALSE; Say("stream: unmapped (%#lx)\n", st); }
}

/* 1 kHz at 48 kHz, one cycle, peak 3277 (-20 dBFS), XNU's table; scaled to the level asked */
static const SHORT Tone48[48] = {
    0, 428, 848, 1254, 1638, 1995, 2317, 2600, 2838, 3028, 3165, 3249, 3277, 3249, 3165, 3028, 2838, 2600, 2317, 1995, 1638, 1254, 848, 428,
    0, -428, -848, -1254, -1638, -1995, -2317, -2600, -2838, -3028, -3165, -3249, -3277, -3249, -3165, -3028, -2838, -2600, -2317, -1995,
    -1638, -1254, -848, -428 };
static ULONG ToneAt, TonePeak;
static VOID Fill(ULONG period, ULONG what)   /* 0 silence, 1 left, 2 right */
{
    SHORT *s = (SHORT *)(Buf + 4096 * period);
    for (ULONG f = 0; f < PERIOD_FRAMES; f++) {
        SHORT v = 0;
        if (what) v = (SHORT)((LONG)Tone48[ToneAt++ % 48] * (LONG)TonePeak / 3277);
        s[2 * f] = what == 1 ? v : 0; s[2 * f + 1] = what == 2 ? v : 0;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
static BOOLEAN WritePeriod(ULONG period)
{
    ULONG64 a = BufDsp + 4096ull * period;
    ULONG w[8] = { (ULONG)a, (ULONG)(a >> 32), MapHandle, PERIOD_BYTES, period, 0, 0, 0 };
    for (ULONG tries = 0; tries < 50; tries++) {
        if (AprSend(APR_SVC_ASM, STREAM_PORT, WRITE_TOKEN | period, ASM_DATA_CMD_WRITE_V2, w, sizeof(w))) return TRUE;
        GlPump(); Sleep(1000);
    }
    return FALSE;
}
static ULONG RegValue(PCWSTR name, ULONG dflt)
{
    ULONG v = dflt; RTL_QUERY_REGISTRY_TABLE q[2] = {0};
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT; q[0].Name = (PWSTR)name; q[0].EntryContext = &v;
    q[0].DefaultType = REG_DWORD; q[0].DefaultData = &dflt; q[0].DefaultLength = sizeof(dflt);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, q, NULL, NULL);
    return v;
}
static ULONG PlayTone(ULONG *st)
{
    ULONG db = RegValue(L"ToneDb", 24), ms = RegValue(L"ToneMs", 1500), mask = RegValue(L"ToneMask", 3);
    if (db < 12) db = 12;
    if (ms > 5000) ms = 5000;
    ULONG64 pk = 32767; for (ULONG i = 0; i < db; i++) pk = pk * 891251u / 1000000u;   /* -1 dB each (64-bit: the first build wrapped) */
    ULONG peak = (ULONG)pk;
    TonePeak = peak; ToneAt = 0;
    ULONG tp = ms / 10, phase[5] = { 30, (mask & 1) ? tp : 0, (mask & 3) == 3 ? 40 : 0, (mask & 2) ? tp : 0, 30 }, kind[5] = { 0, 1, 0, 2, 0 };
    ULONG total = 0; for (ULONG i = 0; i < 5; i++) total += phase[i];
    Say("[%6lu ms] tone: 1 kHz, -%lu dBFS (peak %lu), %lu ms per side, mask %lu, %lu periods\n", Ms(), db, peak, ms, mask, total);
    if (!PortOn) { ULONG s = AfeOn(st); if (s != 4) { Put(L"PlayStep", 1); return 1; } }
    if (!RouteAudio()) { Put(L"PlayStep", 2); return 2; }
    if (!AmpPrepare()) { Put(L"PlayStep", 3); return 3; }
    if (!StreamOn(st)) { AudioFaults("after a refused stream"); StreamOff(); AmpStop(); Put(L"PlayStep", 4); return 4; }
    ExSetTimerResolution(5000, TRUE);
    Returned = 0; WriteDone = 0; WriteErr = 0; Underflows = 0;
    ULONG written = 0, lost = 0;
    #define KIND_OF(n) ({ ULONG _n = (n), _k = 0; for (ULONG _i = 0; _i < 5; _i++) { if (_n < phase[_i]) { _k = kind[_i]; break; } _n -= phase[_i]; } _k; })
    for (ULONG p = 0; p < PERIODS && written < total; p++) { Fill(p, KIND_OF(written)); if (!WritePeriod(p)) lost++; written++; }
    BOOLEAN ampsOn = AmpStart();
    Put(L"AmpsOn", ampsOn);
    AmpStatus("after start");
    ULONG until = Ms() + total * 10 + 3000, said = 0;
    while (Ms() < until && !G.broken && !Stop && (written < total || WriteDone < written)) {
        GlPump();
        ULONG r = InterlockedExchange((volatile LONG *)&Returned, 0);
        for (ULONG p = 0; p < PERIODS; p++) if (r >> p & 1) {
            if (written < total) { Fill(p, KIND_OF(written)); if (!WritePeriod(p)) lost++; written++; }
        }
        if (Ms() >= said) { Put(L"WriteDone", WriteDone); said = Ms() + 500; }
        Sleep(1000);
    }
    #undef KIND_OF
    ExSetTimerResolution(0, FALSE);
    Say("[%6lu ms] tone: %lu periods written, %lu done, %lu write errors, %lu underflows, %lu not sent\n", Ms(), written, WriteDone,
        WriteErr, Underflows, lost);
    AmpStatus("before stop");
    AmpStop();
    AudioFaults("after the tone");
    StreamOff();
    Put(L"WriteDone", WriteDone); Put(L"WriteErr", WriteErr); Put(L"Underflows", Underflows);
    ULONG step = WriteDone >= total && !WriteErr ? (ampsOn ? 7 : 6) : 5;
    Put(L"PlayStep", step);
    return step;
}
