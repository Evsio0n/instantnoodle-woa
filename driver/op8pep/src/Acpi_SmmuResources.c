/* SPDX-License-Identifier: MIT */
/*
 * The resource description qcsmmu registers for \_SB.MMU0 and \_SB.MMU1. It must be exactly the known one: MMU0 uses
 * one clock, MMU1 one clock and one power domain.
 */
#include "op8pep.h"
#include "Acpi_Object.h"
#include "PEP_ResourceInterface.h"

static BOOLEAN TakePackage(OP8_ARGS *Parent, OP8_ARGS *Child)
{
    const ACPI_METHOD_ARGUMENT UNALIGNED *arg = Op8ArgsNext(Parent);
    return arg && arg->Type == ACPI_METHOD_ARGUMENT_PACKAGE && NT_SUCCESS(Op8ArgsInPackage(arg, Child));
}

static BOOLEAN TakeText(OP8_ARGS *Args, const char *Text)
{
    const ACPI_METHOD_ARGUMENT UNALIGNED *arg = Op8ArgsNext(Args);
    return arg && arg->DataLength == strlen(Text) + 1 && Op8ArgIsString(arg, Text);
}

static BOOLEAN TakeNumber(OP8_ARGS *Args, ULONG64 Expected)
{
    const ACPI_METHOD_ARGUMENT UNALIGNED *arg = Op8ArgsNext(Args);
    ULONG64 value;
    if (!arg || arg->Type != ACPI_METHOD_ARGUMENT_INTEGER || arg->DataLength != sizeof(value))
        return FALSE;
    RtlCopyMemory(&value, (const VOID *)arg->Data, sizeof(value));
    return value == Expected;
}

static BOOLEAN Resource(OP8_ARGS *State, const char *Kind, const char *Name, ULONG Action)
{
    OP8_ARGS resource, vote;
    return TakePackage(State, &resource) && TakeText(&resource, Kind) && TakePackage(&resource, &vote) &&
           resource.Cur == resource.End && TakeText(&vote, Name) && TakeNumber(&vote, Action) && vote.Cur == vote.End;
}

static BOOLEAN SmmuState(OP8_ARGS *Component, ULONG Index, ULONG State)
{
    OP8_ARGS args;
    const char *clock = Index ? "gcc_hlos1_vote_gpu_smmu_clk" : "gcc_hlos1_vote_mmu_tcu_clk";
    const char *domain = "gcc_hlos1_vote_gpu_smmu_gds";
    if (!TakePackage(Component, &args) || !TakeText(&args, "FSTATE") || !TakeNumber(&args, State))
        return FALSE;
    if (Index && State == 0 && !Resource(&args, "FOOTSWITCH", domain, 1))
        return FALSE;
    if (!Resource(&args, "CLOCK", clock, State + 1))
        return FALSE;
    if (Index && State == 1 && !Resource(&args, "FOOTSWITCH", domain, 2))
        return FALSE;
    return args.Cur == args.End;
}

NTSTATUS Op8ValidateSmmc(const VOID *Data, ULONG Length)
{
    OP8_ARGS top, device, component;
    ULONG count, i;
    if (!Data || Length != OP8_SMMC_BYTES || !NT_SUCCESS(Op8ArgsBegin(Data, Length, &top, &count)) || count != 2 ||
        top.End != (const UCHAR *)Data + Length)
        return STATUS_INVALID_PARAMETER;
    for (i = 0; i < count; ++i) {
        if (!TakePackage(&top, &device) || !TakeText(&device, "DEVICE") ||
            !TakeText(&device, i ? "\\_SB.MMU1" : "\\_SB.MMU0") || !TakePackage(&device, &component) ||
            device.Cur != device.End || !TakeText(&component, "COMPONENT") || !TakeNumber(&component, 0) ||
            !SmmuState(&component, i, 0) || !SmmuState(&component, i, 1) || component.Cur != component.End)
            return STATUS_DATA_ERROR;
    }
    return top.Cur == top.End ? STATUS_SUCCESS : STATUS_DATA_ERROR;
}
