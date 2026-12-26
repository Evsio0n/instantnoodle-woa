/* SPDX-License-Identifier: MIT */
/*
 * The known definitions of GPU0's twelve components.
 *
 * GpuDefinition compares one method's result with them: idle states, the resource actions of the GRAPHICS component
 * and the number of performance state sets. GpuPstateRecord keeps the set sizes and start states for PEP_Perf.c.
 * Parsing only.
 */
#include "op8pep.h"
#include "Acpi_Object.h"
#include "Acpi_DeviceData.h"

static BOOLEAN GpuText(OP8_ARGS *it, const char *text)
{
    const ACPI_METHOD_ARGUMENT UNALIGNED *arg = Op8ArgsNext(it);
    return arg && arg->DataLength == strlen(text) + 1 && Op8ArgIsString(arg, text);
}

static BOOLEAN GpuNumber(OP8_ARGS *it, ULONG expected)
{
    const ACPI_METHOD_ARGUMENT UNALIGNED *arg = Op8ArgsNext(it);
    ULONG64 v = 0;
    if (!arg || arg->Type != ACPI_METHOD_ARGUMENT_INTEGER || (arg->DataLength != 4 && arg->DataLength != 8))
        return FALSE;
    RtlCopyMemory(&v, (const VOID *)arg->Data, arg->DataLength);
    return v == expected;
}

static BOOLEAN GpuPackage(OP8_ARGS *it, OP8_ARGS *child)
{
    const ACPI_METHOD_ARGUMENT UNALIGNED *arg = Op8ArgsNext(it);
    return arg && arg->Type == ACPI_METHOD_ARGUMENT_PACKAGE && NT_SUCCESS(Op8ArgsInPackage(arg, child));
}

static BOOLEAN GpuNamedState(OP8_ARGS *it, const char *name, ULONG value)
{
    OP8_ARGS child;
    return GpuPackage(it, &child) && GpuText(&child, name) && GpuNumber(&child, value) && child.Cur == child.End;
}

/* GRAPHICS F0 switches on the power domain first and the clocks in this order; F1 is the reverse. */
static BOOLEAN GpuEnter(OP8_ARGS *state, ULONG level)
{
    static const char *const names[] = { "cx_gdsc",           "gpu_cc_cxo_clk",         "gcc_ddrss_gpu_axi_clk",
                                         "gpu_cc_cx_gmu_clk", "gcc_gpu_memnoc_gfx_clk", "gpu_cc_cx_gmu_clk" };
    OP8_ARGS enter;
    if (level > 1 || !GpuPackage(state, &enter) || !GpuText(&enter, "ENTER"))
        return FALSE;
    for (ULONG i = 0; i < (level ? 5u : 6u); i++) {
        ULONG j = level ? 4u - i : i;
        OP8_ARGS action, fields;
        if (!GpuPackage(&enter, &action) || !GpuText(&action, j ? "CLOCK" : "FOOTSWITCH") ||
            !GpuPackage(&action, &fields) || action.Cur != action.End || !GpuText(&fields, names[j]) ||
            !GpuNumber(&fields, j == 5 ? 3 : level + 1))
            return FALSE;
        if (j == 5 && (!GpuNumber(&fields, OP8_GMU_F0_HZ) || !GpuNumber(&fields, 3)))
            return FALSE;
        if (fields.Cur != fields.End)
            return FALSE;
    }
    return enter.Cur == enter.End;
}

static BOOLEAN GpuResetStep(OP8_ARGS *state, ULONG action)
{
    OP8_ARGS step, value;
    if (!GpuPackage(state, &step) || !GpuText(&step, action ? "FOOTSWITCH" : "DELAY") || !GpuPackage(&step, &value) ||
        step.Cur != step.End)
        return FALSE;
    if (action && !GpuText(&value, "cx_gdsc_wa_gemnoc"))
        return FALSE;
    return GpuNumber(&value, action ? action : 1) && value.Cur == value.End;
}

/* Set 0 (reset) is a pulse on the power domain's override; set 1 (override) has no actions. */
static BOOLEAN GpuGraphicsSet(OP8_ARGS *set, ULONG index)
{
    OP8_ARGS state;
    if (index > 1 || !GpuNamedState(set, "PSTATE", 0) || !GpuPackage(set, &state) || !GpuText(&state, "PSTATE") ||
        !GpuNumber(&state, 1))
        return FALSE;
    if (index == 0 && (!GpuResetStep(&state, 2) || !GpuResetStep(&state, 0) || !GpuResetStep(&state, 1)))
        return FALSE;
    return state.Cur == state.End && GpuNamedState(set, "PRELOAD_PSTATE", index) &&
           GpuNamedState(set, "PREPARE_PSTATE", index) && GpuNamedState(set, "ABANDON_PSTATE", index) &&
           set->Cur == set->End;
}

BOOLEAN GpuDefinition(ULONG index, OP8_ARGS top)
{
    static const UCHAR init[12] = { 1, 1, 0, 0, 2, 0, 1, 1, 1, 1, 1, 1 };
    static const UCHAR preload[12] = { 0, 1, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0 };
    static const UCHAR sets[12] = { 6, 2, 4, 4, 6, 3, 6, 6, 6, 6, 6, 6 };
    OP8_ARGS device, component;
    if (index >= 12 || !GpuPackage(&top, &device) || top.Cur != top.End || !GpuText(&device, "DEVICE") ||
        !GpuText(&device, "\\_SB.GPU0") || !GpuPackage(&device, &component) || device.Cur != device.End ||
        !GpuText(&component, "COMPONENT") || !GpuNumber(&component, index))
        return FALSE;
    for (ULONG f = 0; f < Op8IdleLimit(0, index); f++) {
        OP8_ARGS state;
        if (!GpuPackage(&component, &state) || !GpuText(&state, "FSTATE") || !GpuNumber(&state, f) ||
            (index == 1 && !GpuEnter(&state, f)) || state.Cur != state.End)
            return FALSE;
    }
    if (!GpuNamedState(&component, "INIT_FSTATE", init[index]) ||
        (index != 4 && !GpuNamedState(&component, "PRELOAD_FSTATE", preload[index])) ||
        !GpuNamedState(&component, "ABANDON_FSTATE", index == 4 ? 2 : preload[index]))
        return FALSE;
    for (ULONG j = 0; j < sets[index]; j++) {
        OP8_ARGS set;
        if (!GpuPackage(&component, &set) || !GpuText(&set, "PSTATE_SET") || !GpuNumber(&set, j) || set.Cur == set.End)
            return FALSE;
        if (index == 1) {
            if (!GpuGraphicsSet(&set, j))
                return FALSE;
            continue;
        }
        while (set.Cur != set.End) {
            OP8_ARGS entry;
            if (!GpuPackage(&set, &entry) || entry.Cur == entry.End)
                return FALSE;
        }
    }
    return component.Cur == component.End;
}

ULONG GpuIndex(ULONG method)
{
    static const char suffix[] = "0123456789KL";
    for (ULONG i = 0; i < 12; i++)
        if (method == (0x444d0047u | ((ULONG)suffix[i] << 8)))
            return i;
    return 12;
}

static BOOLEAN GpuIs(const ACPI_METHOD_ARGUMENT UNALIGNED *arg, const char *text)
{
    return arg && arg->Type == ACPI_METHOD_ARGUMENT_STRING && arg->DataLength == strlen(text) + 1 &&
           Op8ArgIsString(arg, text);
}

static BOOLEAN GpuReadIndex(OP8_ARGS *it, ULONG *value)
{
    const ACPI_METHOD_ARGUMENT UNALIGNED *arg = Op8ArgsNext(it);
    ULONG64 v = 0;
    if (!arg || arg->Type != ACPI_METHOD_ARGUMENT_INTEGER || (arg->DataLength != 4 && arg->DataLength != 8))
        return FALSE;
    RtlCopyMemory(&v, (const VOID *)arg->Data, arg->DataLength);
    if (v >= OP8_PSTATE_NONE)
        return FALSE;
    *value = (ULONG)v;
    return TRUE;
}

/* One PSTATE_SET body after its number. PSTATE entries must be numbered 0,1,2,... like qcpep's array. */
static BOOLEAN GpuPstateSet(OP8_ARGS set, OP8_GPU_PSTATE_SET *out)
{
    ULONG states = 0, init = OP8_PSTATE_NONE, prepare = OP8_PSTATE_NONE, acted[4] = { 0 };
    BOOLEAN seenInit = FALSE, seenPrepare = FALSE;
    while (set.Cur != set.End) {
        OP8_ARGS entry;
        const ACPI_METHOD_ARGUMENT UNALIGNED *arg = Op8ArgsNext(&set), *name;
        ULONG v;
        if (!arg || arg->Type != ACPI_METHOD_ARGUMENT_PACKAGE || !NT_SUCCESS(Op8ArgsInPackage(arg, &entry)))
            return FALSE;
        name = Op8ArgsNext(&entry);
        if (GpuIs(name, "PSTATE")) {
            if (states >= 128 || !GpuReadIndex(&entry, &v) || v != states)
                return FALSE;
            if (entry.Cur != entry.End)
                acted[v / 32] |= 1u << (v % 32);
            states++;
        } else if (GpuIs(name, "INIT_PSTATE") || GpuIs(name, "PREPARE_PSTATE")) {
            BOOLEAN isInit = GpuIs(name, "INIT_PSTATE");
            if ((isInit ? seenInit : seenPrepare) || !GpuReadIndex(&entry, &v) || entry.Cur != entry.End)
                return FALSE;
            if (isInit) {
                seenInit = TRUE;
                init = v;
            } else {
                seenPrepare = TRUE;
                prepare = v;
            }
        } else if (!name || name->Type != ACPI_METHOD_ARGUMENT_STRING) {
            return FALSE;
        }
    }
    if (!states)
        return FALSE;

    /* A start state outside the set counts as none, and so does a PREPARE state that needs an action. */
    if (init >= states)
        init = OP8_PSTATE_NONE;
    if (prepare >= states || (acted[prepare / 32] & (1u << (prepare % 32))))
        prepare = OP8_PSTATE_NONE;
    out->States = (USHORT)states;
    out->Init = (USHORT)init;
    out->Prepare = (USHORT)prepare;
    out->Reserved = 0;
    return TRUE;
}

BOOLEAN GpuPstateRecord(ULONG index, OP8_ARGS top, OP8_GPU_PSTATE *out)
{
    OP8_ARGS device, component;
    ULONG n = 0;
    RtlZeroMemory(out, sizeof(*out));
    if (index >= 12 || !GpuPackage(&top, &device) || !GpuText(&device, "DEVICE") || !GpuText(&device, "\\_SB.GPU0") ||
        !GpuPackage(&device, &component) || !GpuText(&component, "COMPONENT") || !GpuNumber(&component, index))
        return FALSE;
    while (component.Cur != component.End) {
        OP8_ARGS entry, probe;
        ULONG j;
        if (!GpuPackage(&component, &entry))
            return FALSE;
        probe = entry;
        if (!GpuIs(Op8ArgsNext(&probe), "PSTATE_SET"))
            continue;
        if (n >= OP8_GPU_PSTATE_SETS || !GpuReadIndex(&probe, &j) || j != n || !GpuPstateSet(probe, &out->Set[n]))
            return FALSE;
        n++;
    }
    out->Sets = n;
    return n != 0;
}
