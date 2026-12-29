/* SPDX-License-Identifier: MIT
 *  The two IN2010 MMUs vote on different
 * APSS paths. Never lower either minimum until the matching driver has
 * retired. This code holds smLock before railLock, never the converse.
 * All physical changes go through the same active RSC writer.
 */
enum { AppsBus=1u<<GateApps, GraphicsBus=1u<<GateMmu1 };
static struct {
    ULONG enrolled,live,missed,errors;
    ULONG up[2],down[2],raced,unknown;
} traffic;

static BOOLEAN TrafficVote(ULONG role,BOOLEAN on)
{
    ULONG bit=1u<<role;
    if (!(traffic.enrolled&bit) || !!(traffic.live&bit)==on) return TRUE;
    if (traffic.unknown || Op8FabricFrozen()) return FALSE;
    BOOLEAN ok=role==GateApps?(on?Op8TcuBusActivate():Op8TcuBusPark()):
        Op8MediaBandwidth(TrafficMmu1,0,on?1000000ULL:0);
    if (!ok) {
        traffic.errors++;
        if (Op8MmuBusBroken()) {
            /* An uncertain completion is not evidence of the previous
             * vote either. Do not submit speculative inverses. */
            traffic.unknown|=bit;sm.fault=TRUE;sm.reason=14;
        }
        return FALSE;
    }
    ULONG index=role==GateApps?0:1;
    if (on) {traffic.live|=bit;traffic.up[index]++;}
    else {traffic.live&=~bit;traffic.down[index]++;}
    return TRUE;
}
static VOID TrafficStart(VOID)
{
    if (!g_Op8Features.SmmuBcm) return;
    for (ULONG role=GateApps;role<=GateMmu1;role++) {
        ULONG bit=1u<<role;
        if (!Op8MmuBusUsable(role)) {traffic.missed|=bit;continue;}
        traffic.enrolled|=bit;
        if (!TrafficVote(role,TRUE)) {
            if (traffic.unknown) return;
            /* No command launched. Keep the original firmware minimum
             * untouched and exclude the failed path for this boot. */
            traffic.enrolled&=~bit;traffic.missed|=bit;
        }
    }
}
static BOOLEAN TrafficUp(ULONG role)
{
    if (traffic.unknown) return FALSE;
    if (TrafficVote(role,TRUE)) return TRUE;
    sm.fault=TRUE;sm.reason=14;
    return FALSE;
}
VOID Op8MmuBusStatus(ULONG *out)
{
    EnterSm();
    ULONG row[]={1,g_Op8Features.SmmuBcm,traffic.enrolled,traffic.live,
        traffic.missed,traffic.unknown,traffic.errors,traffic.raced,
        traffic.up[0],traffic.down[0],traffic.up[1],traffic.down[1]};
    RtlCopyMemory(out,row,sizeof(row));LeaveSm();
}
