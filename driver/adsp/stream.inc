/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 adaptation. Derived from instantnoodle-xnu hk_sound.c.
 * Modified 2026-12-02 for board-bounded firmware, translated DMA and the synchronous endpoint contract.
 * See NOTICE.md and LICENSE-APSL-2.0.txt.
 */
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

static PUCHAR Buf; static ULONG64 BufDsp;
static BOOLEAN Mapped, CoppOpen, StreamOpen; static ULONG MapHandle, Copp;
static BOOLEAN StreamOn(ULONG *st)
{
    if (!Buf) {
        if (!AudioDmaBuffer(0, PERIODS * PAGE_SIZE, &Buf, &BufDsp)) return FALSE;
    }
    RtlZeroMemory(Buf, PERIODS * 4096);
    Say("[%6lu ms] stream: periods mapped at DSP address %#llx\n", Ms(), BufDsp);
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

static ULONG RegValue(PCWSTR name, ULONG dflt)
{
    ULONG v = dflt; RTL_QUERY_REGISTRY_TABLE q[2] = {0};
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = (PWSTR)name; q[0].EntryContext = &v;
    q[0].DefaultType = REG_DWORD | (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT); q[0].DefaultData = &dflt; q[0].DefaultLength = sizeof(dflt);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, q, NULL, NULL);
    return v;
}
