/* 2026-12-13:
 * IN2010 rundown1-decoded.txt: GPU 12 components, two MMUs with one each.
 * Do not keep PoFx pointers. Check count before touching the variable-length
 * component array. A different device contract requires separate validation. */
static BOOLEAN Op8ValidTopology(ULONG index, const PEP_DEVICE_REGISTER_V2 *reg)
{
    ULONG i, count = Op8SlotCount(index);
    if (!count || !reg || reg->ComponentCount != count)
        return FALSE;
    for (i = 0; i < count; ++i) {
        const PEP_COMPONENT_V2 *c = reg->Components[i];
        if (!c || c->IdleStateCount != Op8IdleLimit(index, i) || !c->IdleStates)
            return FALSE;
    }
    return TRUE;
}

static BOOLEAN Op8CaptureIdle(OP8_OWNED *owner, PPEP_NOTIFY_COMPONENT_IDLE_STATE p)
{
    if (!owner || !p || owner->Components != Op8SlotCount(owner->Index) ||
        p->Component >= RTL_NUMBER_OF(owner->FState) ||
        p->IdleState >= Op8IdleLimit(owner->Index, p->Component))
        return FALSE;
    if (!RecordDemand(owner, p->Component, p->IdleState))
        return FALSE;
    /* Completion here means a notification was recorded under the firmware
     * hold contract. It cannot be used as evidence of a rail transition. */
    p->Completed = TRUE;
    return TRUE;
}
