/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 adaptation. Derived from instantnoodle-xnu hk_guard.c.
 * Modified 2026-12-02 for board-bounded firmware, translated DMA and the synchronous endpoint contract.
 * See NOTICE.md and LICENSE-APSL-2.0.txt.
 */
/* op8adsp: the speakers' guard, XNU's hk_guard.c (the OnePlus 8 path, "digital" amplifiers without a volume of their own)
   on the samples op8adsp takes from the Windows ring, in place of the protection Android runs in the DSP:
     high-pass  2nd-order Butterworth at 200 Hz (below a phone speaker's resonance it only moves the cone and heats the coil)
     power      averages over 0.2 s, 3 s and 60 s held 3, 6 and 9 dB under a full-scale sine (the level is turned down,
                and comes back as the averages fall, as a speaker cools)
     peaks      no sample above 3 dB under full scale: a limiter that turns down at the sample and lets go in 43 ms
     fade-in    from silence the level climbs 6 dB a block from -90 dB (no step at the speakers)
   Windows' volume is already on the samples (the engine's software volume); the amplifiers play at Android's level, so
   attenuation is 0 here. Integer arithmetic only (Q30). Registry: GuardLeastGain (Q16), GuardLimited (frames). */

#define G_ONE           (1ll << 30)
#define G_FULL          32768
#define PEAK_LIMIT      (3 * 8)
#define RMS_LIMIT       (6 * 8)
#define FAST_LIMIT      (9 * 8)
#define SLOW_LIMIT      (12 * 8)
#define RMS_FRAMES      9600
#define FAST_FRAMES     144000
#define SLOW_FRAMES     2880000
#define RELEASE_SHIFT   11
#define G_MAX_FRAMES    1024
static const ULONG Eighths[48] = {
    1073741824, 1058400094, 1043277569, 1028371116, 1013677647, 999194121, 984917536, 970844937, 956973408, 943300077,
    929822112, 916536722, 903441154, 890532697, 877808678, 865266461, 852903448, 840717079, 828704830, 816864213,
    805192776, 793688102, 782347808, 771169545, 760150998, 749289885, 738583957, 728030996, 717628817, 707375265,
    697268218, 687305580, 677485290, 667805313, 658263644, 648858308, 639587356, 630448869, 621440953, 612561743,
    603809400, 595182112, 586678091, 578295576, 570032831, 561888146, 553859832, 545946228,
};
#define SIX_DB          538145694ull
static const LONG64 HpfB0 = 1054047540, HpfB1 = -2108095079, HpfB2 = 1054047540, HpfA1 = -2107733822, HpfA2 = 1034714513;
static struct {
    ULONG64 gain, level, envelope, digitalLevel;
    LONG64 x1[2], x2[2], y1[2], y2[2];
    ULONG64 rms[2], fast[2], slow[2];
    ULONG64 leastGain; ULONG limited;
} Gd;
static LONG GWork[2 * G_MAX_FRAMES];

static ULONG64 Amplitude(ULONG n)   /* 10^(-n/160) in Q30 */
{
    ULONG64 v = Eighths[n % 48];
    for (ULONG i = 0; i < n / 48 && v; i++) v = v * SIX_DB >> 30;
    return v;
}
static ULONG64 Isqrt(ULONG64 v)
{
    ULONG64 root = 0, bit = 1ull << 62;
    while (bit > v) bit >>= 2;
    while (bit) { if (v >= root + bit) { v -= root + bit; root = (root >> 1) + bit; } else root >>= 1; bit >>= 2; }
    return root;
}
static ULONG64 Headroom(ULONG64 power, ULONG64 limit) { return power <= limit ? G_ONE : (limit << 30) / power; }
static VOID GuardReset(ULONG gainDb)   /* gainDb: extra gain before everything, 0..12 dB (the peak limiter holds it) */
{
    RtlZeroMemory(&Gd, sizeof(Gd));
    if (gainDb > 12) gainDb = 12;
    Gd.gain = (1ull << 60) / Amplitude(8 * gainDb);
    Gd.level = G_ONE; Gd.leastGain = G_ONE;
}
static VOID GuardBlock(SHORT *frames, ULONG count)
{
    ULONG64 sum[2] = { 0, 0 }, g2 = G_ONE, g, start = Gd.level, ceiling, digital = G_ONE, digitalStart = Gd.digitalLevel;
    if (digital > digitalStart) {   /* rising: 6 dB a block, from -90 dB */
        ULONG64 climb = digitalStart * 2 > Amplitude(720) ? digitalStart * 2 : Amplitude(720);
        if (digital > climb) digital = climb;
    }
    for (ULONG i = 0; i < 2 * count; i++) {
        ULONG c = i & 1;
        LONG64 x = (LONG64)frames[i] * (LONG64)Gd.gain >> 22, y;   /* 1/256 of a sample */
        y = (HpfB0 * x + HpfB1 * Gd.x1[c] + HpfB2 * Gd.x2[c] - HpfA1 * Gd.y1[c] - HpfA2 * Gd.y2[c]) >> 30;
        Gd.x2[c] = Gd.x1[c]; Gd.x1[c] = x; Gd.y2[c] = Gd.y1[c]; Gd.y1[c] = y;
        GWork[i] = (LONG)((y + 128) >> 8);
        sum[c] += (ULONG64)((LONG64)GWork[i] * GWork[i]);
    }
    for (ULONG c = 0; c < 2; c++) {
        ULONG64 power = sum[c] / count, h;   /* Q30 of a full-scale square wave; the amplifiers at Android's level */
        Gd.rms[c] = (ULONG64)((LONG64)Gd.rms[c] + ((LONG64)power - (LONG64)Gd.rms[c]) * (LONG64)count / RMS_FRAMES);
        Gd.fast[c] = (ULONG64)((LONG64)Gd.fast[c] + ((LONG64)power - (LONG64)Gd.fast[c]) * (LONG64)count / FAST_FRAMES);
        Gd.slow[c] = (ULONG64)((LONG64)Gd.slow[c] + ((LONG64)power - (LONG64)Gd.slow[c]) * (LONG64)count / SLOW_FRAMES);
        if ((h = Headroom(Gd.rms[c], Amplitude(2 * RMS_LIMIT))) < g2) g2 = h;
        if ((h = Headroom(Gd.fast[c], Amplitude(2 * FAST_LIMIT))) < g2) g2 = h;
        if ((h = Headroom(Gd.slow[c], Amplitude(2 * SLOW_LIMIT))) < g2) g2 = h;
    }
    g = Isqrt(g2 << 30);
    if (g > G_ONE) g = G_ONE;
    if (g < Gd.leastGain) Gd.leastGain = g;
    ceiling = (ULONG64)G_FULL * Amplitude(PEAK_LIMIT) >> 30;
    for (ULONG f = 0; f < count; f++) {
        ULONG64 gain = (ULONG64)((LONG64)start + ((LONG64)g - (LONG64)start) * (LONG64)(f + 1) / (LONG64)count);
        ULONG64 levelOut = (ULONG64)((LONG64)digitalStart + ((LONG64)digital - (LONG64)digitalStart) * (LONG64)(f + 1) / (LONG64)count);
        LONG64 y[2]; ULONG64 level, peakGain = 65536;
        for (ULONG c = 0; c < 2; c++) y[c] = (LONG64)GWork[2 * f + c] * (LONG64)gain >> 30;
        level = (ULONG64)(y[0] < 0 ? -y[0] : y[0]);
        if ((ULONG64)(y[1] < 0 ? -y[1] : y[1]) > level) level = (ULONG64)(y[1] < 0 ? -y[1] : y[1]);
        Gd.envelope -= Gd.envelope >> RELEASE_SHIFT;
        if (level << 16 > Gd.envelope) Gd.envelope = level << 16;
        if (Gd.envelope > ceiling << 16) { peakGain = (ceiling << 32) / Gd.envelope; Gd.limited++; }
        for (ULONG c = 0; c < 2; c++) {
            LONG64 out = (y[c] * (LONG64)peakGain >> 16) * (LONG64)levelOut >> 30;
            out = out > G_FULL - 1 ? G_FULL - 1 : out < -G_FULL ? -G_FULL : out;
            frames[2 * f + c] = (SHORT)out;
        }
    }
    Gd.level = g; Gd.digitalLevel = digital;
}
static VOID GuardProcess(SHORT *frames, ULONG count)
{
    while (count) { ULONG n = count < G_MAX_FRAMES ? count : G_MAX_FRAMES; GuardBlock(frames, n); frames += 2 * n; count -= n; }
}
