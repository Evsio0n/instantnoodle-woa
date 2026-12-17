/* SPDX-License-Identifier: MIT */
#pragma once
#include "api.h"
/* Each transport has one passive-level worker. Its file reference pins the
   provider until the last call returns and the edge has been detached. */
static PFILE_OBJECT QrProviderFile;
static struct qr_api QrApi;
static ULONG64 QrToken;
static NTSTATUS QrConnect(void)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(OP8_QRTR_NAME);
    PDEVICE_OBJECT device;
    NTSTATUS s=IoGetDeviceObjectPointer(&name,FILE_READ_DATA,&QrProviderFile,&device);
    if (!NT_SUCCESS(s)) return s;
    KEVENT event; IO_STATUS_BLOCK io={0};
    KeInitializeEvent(&event,NotificationEvent,FALSE);
    PIRP irp=IoBuildDeviceIoControlRequest(OP8_QRTR_QUERY,device,NULL,0,&QrApi,sizeof(QrApi),TRUE,&event,&io);
    if (!irp) s=STATUS_INSUFFICIENT_RESOURCES;
    else {
        s=IoCallDriver(device,irp);
        if(s==STATUS_PENDING) { KeWaitForSingleObject(&event,Executive,KernelMode,FALSE,NULL); s=io.Status; }
        if(NT_SUCCESS(s)) {
            if(io.Information!=sizeof(QrApi) || QrApi.size!=sizeof(QrApi) || QrApi.version!=OP8_QRTR_ABI) s=STATUS_REVISION_MISMATCH;
            else s=QrApi.attach(OP8_QRTR_EDGE,&QrToken);
        }
    }
    if(!NT_SUCCESS(s)) { ObDereferenceObject(QrProviderFile); QrProviderFile=NULL; }
    return s;
}
static void QrDisconnect(void)
{
    if(QrProviderFile) { QrApi.detach(QrToken); QrToken=0; ObDereferenceObject(QrProviderFile); QrProviderFile=NULL; }
}
struct op8_qrtr_directory { struct op8_qrtr_server result; };
static inline const struct op8_qrtr_server *qr_lookup(struct op8_qrtr_directory *d,bool address,uint32_t a,uint32_t b)
{
    return QrApi.lookup(QrToken,address,a,b,&d->result) ? &d->result : NULL;
}
#define op8_qrtr_at(d,n,p) qr_lookup((d),true,(n),(p))
#define op8_qrtr_find(d,s,i) qr_lookup((d),false,(s),(i))
#define op8_qrtr_server_event(d,a,s,i,n,p) QrApi.update(QrToken,(a),(s),(i),(n),(p))
#define op8_qrtr_forget(d,n,a) QrApi.forget(QrToken,(n),(a))
