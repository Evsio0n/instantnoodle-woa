/* 2026-12-14:
 * qcdx's power control GUID {c9a3994a-e72c-4e73-8c8f-41225dcdc154} is Clock_SelectExternalSource (public EFIClock.h:
 * ClockId, FreqHz, Source, Divider, VAL_M, VAL_N, VAL_2D; FreqHz 0 = no voltage scaling). qcdx r21 (0x140281148)
 * sends CHAR Name[128], the six ULONGs at 128..151, its tag 'MSPR' at 184, an event at 192 and a result pointer at
 * 200: in 0xD0, out 12. A synchronous answer is {3, status}; anything else makes it wait 2 s for a completion.
 * In #18 op8pep answered every one with STATUS_NOT_SUPPORTED and qcdx retried (a burst of 9 and one of 3 each second).
 *
 * qcpep 39fafcd6 (dispatcher 0x140079A10, code 3 -> 0x140076460 -> 0x1400F2670 name lookup -> 0x1400F3400 ->
 * 0x1400F85C0), at PASSIVE_LEVEL:
 *   - name not in its clock table: {3, 0xC0000001};
 *   - FreqHz != 0: the first frequency-plan row of the clock's domain with Hz >= FreqHz gives the voltage corner;
 *     no such row: {3, 0xC0000001};
 *   - otherwise it stores {FreqHz, Source, Divider, M, N, corner} as the domain's configuration (0x1400F7B60) and
 *     answers {3, 0}. VAL_2D is not used.
 *   The registers (CFG_RCGR source/divider/mode, M, ~(N-M), ~N, then CMD_RCGR UPDATE, 0x1400FF7B0) and the rail
 *   vote are written only when the domain is enabled through the PEP; otherwise the record waits for the first
 *   enable (0x1400F6FA0). On this board no ACPI resource enables a display clock (the OP8 SSDT GxMD has none), so
 *   stock only records. op8pep does the same: it checks, records and answers like stock, and never writes a clock
 *   register or votes a rail.
 * For the record it also reads the domain's CMD/CFG (and M/N/D when the live mode is dual-edge) read-only, so a run
 * shows whether qcdx's setting equals what UEFI left in the hardware. The page is mapped at PASSIVE_LEVEL only; qcdx
 * sends this only while it drives the display (disp_cc AHB and MMCX on).
 * Table: the disp_cc clocks of qcpep 39fafcd6 (descriptors 0x14018d140..0x14018df80), domain RCG addresses, M/N
 * widths and plans copied from it. Rows qcpep gates by chip family/version (dp/edp pixel 675 MHz, edp pixel
 * 371.5 MHz, edp link 594 MHz) are not evaluated here: a FreqHz that only they cover gets 0xC0000001 (qcpep may
 * answer 0). Names outside the display clock controller get 0xC0000001 (qcpep knows every clock). */

static const GUID Op8GuidSelectExtSource =
    {0xc9a3994a, 0xe72c, 0x4e73, {0x8c, 0x8f, 0x41, 0x22, 0x5d, 0xcd, 0xc1, 0x54}};

#define OP8_EXT_PAGE      0x0AF02000ULL           /* disp_cc RCG page; every domain below lies in it */
#define OP8_EXT_FAIL      ((NTSTATUS)0xC0000001L) /* qcpep's only failure answer for code 3 */
#define OP8_EXT_NAME      128
#define OP8_EXT_IN_MIN    (OP8_EXT_NAME + 6 * sizeof(ULONG))
#define OP8_EXT_LOG_FIRST 8                       /* logged requests per domain before only changes are logged */

#ifndef OP8_EXT_MAP
#define OP8_EXT_MAP(pa, len)   MmMapIoSpaceEx((pa), (len), PAGE_READONLY | PAGE_NOCACHE)
#define OP8_EXT_UNMAP(va, len) MmUnmapIoSpace((va), (len))
#define OP8_EXT_READ(va)       READ_REGISTER_ULONG((volatile ULONG *)(va))
#endif

typedef struct _OP8_EXT_ROW {
    ULONG  Hz;
    USHORT Corner;
    USHORT Gated;   /* 1 = qcpep keeps this row only for some chip family/version */
} OP8_EXT_ROW;

static const OP8_EXT_ROW Op8PlanXo[]       = {{19200000, 0x30, 0}, {0, 0, 0}};
static const OP8_EXT_ROW Op8PlanAhb[]      = {{19200000, 0x30, 0}, {37500000, 0x80, 0}, {75000000, 0x100, 0}, {0, 0, 0}};
static const OP8_EXT_ROW Op8PlanByte[]     = {{19200000, 0x30, 0}, {187500000, 0x40, 0}, {300000000, 0x80, 0},
                                              {358000000, 0xC0, 0}, {0, 0, 0}};
static const OP8_EXT_ROW Op8PlanPclk[]     = {{19200000, 0x30, 0}, {300000000, 0x40, 0}, {480000000, 0x80, 0},
                                              {625000000, 0xC0, 0}, {0, 0, 0}};
static const OP8_EXT_ROW Op8PlanDpLink[]   = {{19200000, 0x30, 0}, {270000000, 0x40, 0}, {540000000, 0xC0, 0},
                                              {810000000, 0x100, 0}, {0, 0, 0}};
static const OP8_EXT_ROW Op8PlanDpPixel[]  = {{19200000, 0x30, 0}, {337500000, 0x40, 0}, {675000000, 0xC0, 1},
                                              {675000000, 0x100, 1}, {0, 0, 0}};
static const OP8_EXT_ROW Op8PlanCrypto[]   = {{12800000, 0x30, 0}, {180000000, 0x40, 0}, {360000000, 0xC0, 0},
                                              {540000000, 0x100, 0}, {0, 0, 0}};
static const OP8_EXT_ROW Op8PlanEdpLink[]  = {{19200000, 0x30, 0}, {270000000, 0x40, 0}, {594000000, 0x80, 1},
                                              {594000000, 0xC0, 1}, {810000000, 0x100, 0}, {0, 0, 0}};
static const OP8_EXT_ROW Op8PlanEdpPixel[] = {{19200000, 0x30, 0}, {337500000, 0x40, 0}, {371500000, 0x80, 1},
                                              {675000000, 0xC0, 1}, {675000000, 0x100, 1}, {0, 0, 0}};
static const OP8_EXT_ROW Op8PlanMdp[]      = {{19200000, 0x30, 0}, {171428571, 0x40, 0}, {300000000, 0x80, 0},
                                              {345000000, 0xC0, 0}, {460000000, 0x100, 0}, {0, 0, 0}};

typedef struct _OP8_EXT_DOMAIN {
    const OP8_EXT_ROW *Plan;
    USHORT Rcg;     /* CMD_RCGR offset in the page; CFG +4, M +8, N +0xC, D +0x10 */
    UCHAR  Mnd;     /* M/N/D width, 0 = no counter */
    UCHAR  Pad;
} OP8_EXT_DOMAIN;

enum {
    ExtAhb, ExtByte0, ExtByte1, ExtPclk0, ExtPclk1, ExtEsc0, ExtEsc1, ExtDpLink, ExtDpLink1, ExtDpPixel, ExtDpPixel1,
    ExtDpPixel2, ExtDpAux, ExtDpAux1, ExtDpCrypto, ExtDpCrypto1, ExtEdpPixel, ExtEdpLink, ExtEdpAux, ExtEdpGtc, ExtMdp,
    ExtRot, ExtVsync, OP8_EXT_DOMAINS
};

static const OP8_EXT_DOMAIN Op8ExtDomain[OP8_EXT_DOMAINS] = {
    [ExtAhb] = {Op8PlanAhb, 0x2bc, 0, 0},           [ExtByte0] = {Op8PlanByte, 0x110, 0, 0},
    [ExtByte1] = {Op8PlanByte, 0x12c, 0, 0},        [ExtPclk0] = {Op8PlanPclk, 0x098, 8, 0},
    [ExtPclk1] = {Op8PlanPclk, 0x0b0, 8, 0},        [ExtEsc0] = {Op8PlanXo, 0x148, 0, 0},
    [ExtEsc1] = {Op8PlanXo, 0x160, 0, 0},           [ExtDpLink] = {Op8PlanDpLink, 0x178, 0, 0},
    [ExtDpLink1] = {Op8PlanDpLink, 0x20c, 0, 0},    [ExtDpPixel] = {Op8PlanDpPixel, 0x1ac, 16, 0},
    [ExtDpPixel1] = {Op8PlanDpPixel, 0x1c4, 16, 0}, [ExtDpPixel2] = {Op8PlanDpPixel, 0x1f4, 16, 0},
    [ExtDpAux] = {Op8PlanXo, 0x1dc, 0, 0},          [ExtDpAux1] = {Op8PlanXo, 0x240, 0, 0},
    [ExtDpCrypto] = {Op8PlanCrypto, 0x194, 0, 0},   [ExtDpCrypto1] = {Op8PlanCrypto, 0x228, 0, 0},
    [ExtEdpPixel] = {Op8PlanEdpPixel, 0x258, 16, 0},[ExtEdpLink] = {Op8PlanEdpLink, 0x270, 0, 0},
    [ExtEdpAux] = {Op8PlanXo, 0x28c, 0, 0},         [ExtEdpGtc] = {Op8PlanXo, 0x2a4, 0, 0},
    [ExtMdp] = {Op8PlanMdp, 0x0c8, 0, 0},           [ExtRot] = {Op8PlanMdp, 0x0e0, 0, 0},
    [ExtVsync] = {Op8PlanXo, 0x0f8, 0, 0},
};

typedef struct _OP8_EXT_CLOCK {
    const char *Name;
    UCHAR Domain;
} OP8_EXT_CLOCK;

static const OP8_EXT_CLOCK Op8ExtClock[] = {
    {"disp_cc_mdss_ahb_clk", ExtAhb},                 {"disp_cc_mdss_non_gdsc_ahb_clk", ExtAhb},
    {"disp_cc_mdss_rscc_ahb_clk", ExtAhb},            {"disp_cc_mdss_byte0_clk", ExtByte0},
    {"disp_cc_mdss_byte0_intf_clk", ExtByte0},        {"disp_cc_mdss_byte1_clk", ExtByte1},
    {"disp_cc_mdss_byte1_intf_clk", ExtByte1},        {"disp_cc_mdss_dp_aux1_clk", ExtDpAux1},
    {"disp_cc_mdss_dp_aux_clk", ExtDpAux},            {"disp_cc_mdss_dp_crypto1_clk", ExtDpCrypto1},
    {"disp_cc_mdss_dp_crypto_clk", ExtDpCrypto},      {"disp_cc_mdss_spdm_dp_crypto_clk", ExtDpCrypto},
    {"disp_cc_mdss_dp_link1_clk", ExtDpLink1},        {"disp_cc_mdss_dp_link1_intf_clk", ExtDpLink1},
    {"disp_cc_mdss_dp_link_clk", ExtDpLink},          {"disp_cc_mdss_dp_link_intf_clk", ExtDpLink},
    {"disp_cc_mdss_dp_pixel1_clk", ExtDpPixel1},      {"disp_cc_mdss_spdm_dp_pixel1_clk", ExtDpPixel1},
    {"disp_cc_mdss_dp_pixel2_clk", ExtDpPixel2},      {"disp_cc_mdss_dp_pixel_clk", ExtDpPixel},
    {"disp_cc_mdss_spdm_dp_pixel_clk", ExtDpPixel},   {"disp_cc_mdss_edp_aux_clk", ExtEdpAux},
    {"disp_cc_mdss_edp_gtc_clk", ExtEdpGtc},          {"disp_cc_mdss_edp_link_clk", ExtEdpLink},
    {"disp_cc_mdss_edp_link_intf_clk", ExtEdpLink},   {"disp_cc_mdss_edp_pixel_clk", ExtEdpPixel},
    {"disp_cc_mdss_esc0_clk", ExtEsc0},               {"disp_cc_mdss_esc1_clk", ExtEsc1},
    {"disp_cc_mdss_mdp_clk", ExtMdp},                 {"disp_cc_mdss_mdp_lut_clk", ExtMdp},
    {"disp_cc_mdss_spdm_mdp_clk", ExtMdp},            {"disp_cc_mdss_pclk0_clk", ExtPclk0},
    {"disp_cc_mdss_spdm_pclk0_clk", ExtPclk0},        {"disp_cc_mdss_pclk1_clk", ExtPclk1},
    {"disp_cc_mdss_spdm_pclk1_clk", ExtPclk1},        {"disp_cc_mdss_rot_clk", ExtRot},
    {"disp_cc_mdss_spdm_rot_clk", ExtRot},            {"disp_cc_mdss_rscc_vsync_clk", ExtVsync},
    {"disp_cc_mdss_vsync_clk", ExtVsync},
};

/* Flags of a domain record. */
#define OP8_EXT_SNAPSHOT   0x01u  /* CMD/CFG were read for the last request */
#define OP8_EXT_MATCH      0x02u  /* the live registers equal what qcpep would program */
#define OP8_EXT_MND_READ   0x04u  /* M/N/D were read (live mode dual-edge on a counter domain) */
#define OP8_EXT_ROOT_OFF   0x08u  /* CMD_RCGR bit 31 */
#define OP8_EXT_DUAL       0x10u  /* request asks for the M/N counter (M != 0 && M < N) */
#define OP8_EXT_NO_COUNTER 0x20u  /* ... on a domain without one */
#define OP8_EXT_GATED      0x40u  /* a gated plan row was passed over */

typedef struct _OP8_EXT_RECORD {
    ULONG Requests, Hz, Source, Divider, M, N, TwoD, Corner, Answer, Clock, Cmd, Cfg, RegM, RegN, RegD, Flags;
} OP8_EXT_RECORD;
C_ASSERT(sizeof(OP8_EXT_RECORD) == 16 * sizeof(ULONG));

/* Head: version, requests, accepted, unknown name, no plan row, bad buffer, snapshots, no snapshot, match, differ,
 * domains, unterminated name. */
typedef struct _OP8_EXT_STATE {
    KSPIN_LOCK Lock;        /* zero is the initialized state (KeInitializeSpinLock stores 0) */
    PVOID Page;
    ULONG Head[12];
    CHAR Unknown[32];       /* last name that is not a display clock, cut to 31 characters */
    OP8_EXT_RECORD Domain[OP8_EXT_DOMAINS];
} OP8_EXT_STATE;
static OP8_EXT_STATE g_Op8Ext;
C_ASSERT(OP8_EXT_STATUS_WORDS == 12 + 8 + OP8_EXT_DOMAINS * 16);

static BOOLEAN Op8ExtIsRequest(const GUID *Code)
{
    return Code && RtlEqualMemory(Code, &Op8GuidSelectExtSource, sizeof(GUID));
}

/* qcpep 0x1400F9938: the first applicable row with Hz >= FreqHz. */
static BOOLEAN Op8ExtCorner(const OP8_EXT_ROW *Plan, ULONG Hz, PULONG Corner, PULONG Flags)
{
    for (; Plan->Hz; Plan++) {
        if (Plan->Hz < Hz)
            continue;
        if (Plan->Gated) {
            *Flags |= OP8_EXT_GATED;
            continue;
        }
        *Corner = Plan->Corner;
        return TRUE;
    }
    return FALSE;
}

static ULONG Op8ExtFind(const UCHAR *Name, ULONG Length)
{
    for (ULONG i = 0; i < RTL_NUMBER_OF(Op8ExtClock); i++) {
        const char *t = Op8ExtClock[i].Name;
        ULONG k = 0;
        while (k < Length && t[k] && (UCHAR)t[k] == Name[k])
            k++;
        if (k == Length && !t[k])
            return i;
    }
    return MAXULONG;
}

static PVOID Op8ExtPage(VOID)
{
    PVOID page = InterlockedCompareExchangePointer(&g_Op8Ext.Page, NULL, NULL);
    if (page || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return page;
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = OP8_EXT_PAGE;
    PVOID mapped = OP8_EXT_MAP(pa, PAGE_SIZE);
    if (!mapped)
        return NULL;
    page = InterlockedCompareExchangePointer(&g_Op8Ext.Page, mapped, NULL);
    if (page) {
        OP8_EXT_UNMAP(mapped, PAGE_SIZE);
        return page;
    }
    return mapped;
}

/* What qcpep 0x1400FF6F0 would program, compared with the live registers (read-only). */
static ULONG Op8ExtCompare(const OP8_EXT_DOMAIN *d, const ULONG *v, ULONG Cfg, ULONG RegM, ULONG RegN, ULONG RegD,
                           ULONG Flags)
{
    UCHAR src = (UCHAR)v[1], div2x = (UCHAR)v[2];
    USHORT m = (USHORT)v[3], n = (USHORT)v[4];
    ULONG hid = div2x ? (ULONG)(div2x - 1) & 0x1Fu : 0;
    BOOLEAN dual = m != 0 && m < n;
    BOOLEAN match = ((Cfg >> 8) & 7u) == (src & 7u) && (Cfg & 0x1Fu) == hid &&
                    (Cfg & 0x3000u) == (dual ? 0x2000u : 0) && !(Cfg & 0x100000u);
    if (dual) {
        Flags |= OP8_EXT_DUAL;
        if (!d->Mnd) {
            Flags |= OP8_EXT_NO_COUNTER;
        } else if (match) {
            ULONG mask = (1u << d->Mnd) - 1;
            match = (Flags & OP8_EXT_MND_READ) && (RegM & mask) == ((ULONG)m & mask) &&
                    (RegN & mask) == (~(ULONG)(n - m) & mask) && (RegD & mask) == (~(ULONG)n & mask);
        }
    }
    return match ? (Flags | OP8_EXT_MATCH) : Flags;
}

/* PEP_DPM_POWER_CONTROL_REQUEST with Op8GuidSelectExtSource from an owned device. */
static VOID Op8ExtSource(OP8_OWNED *o, PPEP_POWER_CONTROL_REQUEST p)
{
    const UCHAR *in = (const UCHAR *)p->InBuffer;
    ULONG *out = (ULONG *)p->OutBuffer;
    ULONG v[6] = {0}, length = 0, clock = MAXULONG, domain = MAXULONG, corner = 0, flags = 0;
    ULONG cmd = 0, cfg = 0, regM = 0, regN = 0, regD = 0;
    NTSTATUS answer = OP8_EXT_FAIL;
    BOOLEAN log = FALSE;
    KIRQL irql;

    if (!in || p->InBufferSize < OP8_EXT_IN_MIN || !out || p->OutBufferSize < 3 * sizeof(ULONG)) {
        KeAcquireSpinLock(&g_Op8Ext.Lock, &irql);
        g_Op8Ext.Head[0] = 1;
        g_Op8Ext.Head[1]++;
        g_Op8Ext.Head[5]++;
        KeReleaseSpinLock(&g_Op8Ext.Lock, irql);
        p->BytesReturned = 0;
        p->Status = STATUS_INVALID_PARAMETER;
        Op8Log(OP8EV_EXT_SOURCE, STATUS_INVALID_PARAMETER, ((ULONG64)o->Index << 56) | 0xFFFF00000000ULL,
               ((ULONG64)p->InBufferSize << 32) | (ULONG)p->OutBufferSize);
        return;
    }
    RtlCopyMemory(v, in + OP8_EXT_NAME, sizeof(v));
    while (length < OP8_EXT_NAME && in[length])
        length++;
    if (length < OP8_EXT_NAME)
        clock = Op8ExtFind(in, length);
    if (clock != MAXULONG) {
        domain = Op8ExtClock[clock].Domain;
        if (!v[0] || Op8ExtCorner(Op8ExtDomain[domain].Plan, v[0], &corner, &flags))
            answer = STATUS_SUCCESS;
        PVOID page = Op8ExtPage();
        if (page) {
            const OP8_EXT_DOMAIN *d = &Op8ExtDomain[domain];
            PUCHAR r = (PUCHAR)page + d->Rcg;
            cmd = OP8_EXT_READ(r);
            cfg = OP8_EXT_READ(r + 4);
            flags |= OP8_EXT_SNAPSHOT | ((cmd & 0x80000000u) ? OP8_EXT_ROOT_OFF : 0);
            if (d->Mnd && (cfg & 0x3000u)) {
                regM = OP8_EXT_READ(r + 8);
                regN = OP8_EXT_READ(r + 0xC);
                regD = OP8_EXT_READ(r + 0x10);
                flags |= OP8_EXT_MND_READ;
            }
            flags = Op8ExtCompare(d, v, cfg, regM, regN, regD, flags);
        }
    }

    KeAcquireSpinLock(&g_Op8Ext.Lock, &irql);
    g_Op8Ext.Head[0] = 1;
    g_Op8Ext.Head[1]++;
    g_Op8Ext.Head[10] = OP8_EXT_DOMAINS;
    if (clock == MAXULONG) {
        g_Op8Ext.Head[length < OP8_EXT_NAME ? 3 : 11]++;
        ULONG k = length < sizeof(g_Op8Ext.Unknown) - 1 ? length : sizeof(g_Op8Ext.Unknown) - 1;
        RtlCopyMemory(g_Op8Ext.Unknown, in, k);
        RtlZeroMemory(g_Op8Ext.Unknown + k, sizeof(g_Op8Ext.Unknown) - k);
        log = TRUE;
    } else {
        OP8_EXT_RECORD *r = &g_Op8Ext.Domain[domain];
        g_Op8Ext.Head[answer == STATUS_SUCCESS ? 2 : 4]++;
        if (flags & OP8_EXT_SNAPSHOT)
            g_Op8Ext.Head[(flags & OP8_EXT_MATCH) ? 8 : 9]++;
        g_Op8Ext.Head[(flags & OP8_EXT_SNAPSHOT) ? 6 : 7]++;
        log = r->Requests < OP8_EXT_LOG_FIRST || r->Hz != v[0] || r->Source != v[1] || r->Divider != v[2] ||
              r->M != v[3] || r->N != v[4] || r->TwoD != v[5] || r->Answer != (ULONG)answer || r->Clock != clock ||
              ((r->Flags ^ flags) & OP8_EXT_MATCH);
        r->Requests++;
        r->Hz = v[0]; r->Source = v[1]; r->Divider = v[2]; r->M = v[3]; r->N = v[4]; r->TwoD = v[5];
        r->Corner = corner; r->Answer = (ULONG)answer; r->Clock = clock;
        r->Cmd = cmd; r->Cfg = cfg; r->RegM = regM; r->RegN = regN; r->RegD = regD; r->Flags = flags;
    }
    KeReleaseSpinLock(&g_Op8Ext.Lock, irql);

    out[0] = 3;
    out[1] = (ULONG)answer;
    out[2] = 0;
    p->BytesReturned = 3 * sizeof(ULONG);
    p->Status = answer;
    if (log)
        Op8Log(OP8EV_EXT_SOURCE, answer,
               ((ULONG64)o->Index << 56) | ((ULONG64)(clock & 0xFFu) << 48) | ((ULONG64)(corner & 0xFFFFu) << 32) | v[0],
               (ULONG64)(UCHAR)v[1] | ((ULONG64)(UCHAR)v[2] << 8) | ((ULONG64)(USHORT)v[3] << 16) |
               ((ULONG64)(USHORT)v[4] << 32) | ((ULONG64)(USHORT)v[5] << 48));
}

/* Status_ExtSourceV1: Head[12], Unknown (8 words), then one 16-word record per domain (enum order above). */
VOID Op8ReadExtSource(ULONG *Out)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_Op8Ext.Lock, &irql);
    RtlCopyMemory(Out, g_Op8Ext.Head, sizeof(g_Op8Ext.Head));
    RtlCopyMemory(Out + 12, g_Op8Ext.Unknown, sizeof(g_Op8Ext.Unknown));
    RtlCopyMemory(Out + 20, g_Op8Ext.Domain, sizeof(g_Op8Ext.Domain));
    KeReleaseSpinLock(&g_Op8Ext.Lock, irql);
}
