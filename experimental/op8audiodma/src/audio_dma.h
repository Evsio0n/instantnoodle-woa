// SPDX-License-Identifier: MIT
// IN2010 board DMA ownership interface. The board's audio requester PDO must
// expose this interface only while it can supply isolated stream 0x1801 DMA.
// Opening it pins the provider's resources until the handle is released.
#pragma once

static const GUID Op8AudioDmaOwner = {0xc46acff2, 0x484e, 0x4b5c, {0xb9, 0x0e, 0x41, 0x1d, 0x7f, 0xf8, 0x13, 0x05}};
#define OP8_AUDIO_DMA_BYTES (8 * PAGE_SIZE)

typedef struct {
    PVOID cpu;
    PHYSICAL_ADDRESS logical;
} OP8_DMA_COMMON;

static PFILE_OBJECT DmaFile;
static PDMA_ADAPTER DmaAdapter;
static OP8_DMA_COMMON DmaStreams[2];

static NTSTATUS AudioDmaOpen(VOID)
{
    PWSTR list = NULL;
    NTSTATUS st = IoGetDeviceInterfaces(&Op8AudioDmaOwner, NULL, 0, &list);
    if (!NT_SUCCESS(st))
        return st;
    SIZE_T first = 0;
    while (list && list[first])
        first++;
    if (!first || list[first + 1]) {
        if (list)
            ExFreePool(list);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    UNICODE_STRING name;
    PDEVICE_OBJECT stack;
    RtlInitUnicodeString(&name, list);
    st = IoGetDeviceObjectPointer(&name, FILE_READ_DATA, &DmaFile, &stack);
    ExFreePool(list);
    if (!NT_SUCCESS(st))
        return st;

    PDEVICE_OBJECT pdo = IoGetDeviceAttachmentBaseRef(stack);
    DEVICE_DESCRIPTION request = {0};
    request.Version = DEVICE_DESCRIPTION_VERSION3;
    request.InterfaceType = PNPBus;
    request.Master = TRUE;
    request.ScatterGather = TRUE;
    request.Dma32BitAddresses = TRUE;
    request.DmaAddressWidth = 32;
    request.MaximumLength = OP8_AUDIO_DMA_BYTES;
    ULONG registers = 0;
    DmaAdapter = IoGetDmaAdapter(pdo, &request, &registers);
    ObDereferenceObject(pdo);
    if (!DmaAdapter) {
        ObDereferenceObject(DmaFile);
        DmaFile = NULL;
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return STATUS_SUCCESS;
}

static BOOLEAN AudioDmaBuffer(ULONG stream, ULONG bytes, PUCHAR *cpu, ULONG64 *address)
{
    if (stream >= RTL_NUMBER_OF(DmaStreams) || bytes != OP8_AUDIO_DMA_BYTES || !DmaAdapter)
        return FALSE;
    OP8_DMA_COMMON *b = &DmaStreams[stream];
    if (!b->cpu) {
        b->cpu = DmaAdapter->DmaOperations->AllocateCommonBuffer(DmaAdapter, bytes, &b->logical, FALSE);
        if (!b->cpu)
            return FALSE;
        if (b->logical.QuadPart < 0 || (ULONGLONG)b->logical.QuadPart > MAXULONG - (bytes - 1) ||
            (b->logical.LowPart & (PAGE_SIZE - 1))) {
            DmaAdapter->DmaOperations->FreeCommonBuffer(DmaAdapter, bytes, b->logical, b->cpu, FALSE);
            b->cpu = NULL;
            return FALSE;
        }
        RtlZeroMemory(b->cpu, bytes);
    }
    *cpu = b->cpu;
    // The audio DSP protocol carries SID[3:0] in the high word on this board.
    // The low word is the device-logical address returned by the OS DMA adapter.
    *address = (1ull << 32) | b->logical.LowPart;
    return TRUE;
}

static VOID AudioDmaClose(VOID)
{
    if (DmaAdapter) {
        for (ULONG i = 0; i < RTL_NUMBER_OF(DmaStreams); i++) {
            OP8_DMA_COMMON *b = &DmaStreams[i];
            if (b->cpu) {
                DmaAdapter->DmaOperations->FreeCommonBuffer(DmaAdapter, OP8_AUDIO_DMA_BYTES, b->logical, b->cpu, FALSE);
                b->cpu = NULL;
            }
        }
        DmaAdapter->DmaOperations->PutDmaAdapter(DmaAdapter);
        DmaAdapter = NULL;
    }
    if (DmaFile) {
        ObDereferenceObject(DmaFile);
        DmaFile = NULL;
    }
}
