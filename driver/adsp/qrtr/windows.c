/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md
 * and LICENSE-APSL-2.0.txt. */
/*
 * Copy op8qrtr's ADSP snapshot and local channel counters to the binary
 * QrtrDirectoryV1 value. Only the LPASS worker publishes or ends the edge.
 */
#include "../op8adsp.h"
#include "windows.h"

struct aq_channel Qr;
static ULONG QrPublished;
static ULONG QrLastPackets, QrLastFrames, QrLastInvalid, QrLastDrop;
static ULONGLONG QrSessionTime;

VOID QrPublish(BOOLEAN force)
{
    struct qr_snapshot view;
    if (!QrApi.snapshot(QrToken, &view))
        return;
    if (!force && QrPublished == Qr.changed && QrLastPackets == Qr.packets && QrLastFrames == Qr.sent &&
        QrLastInvalid == Qr.invalid && QrLastDrop == view.dropped)
        return;

    typedef struct {
        ULONG version, size;
        ULONGLONG sessionTime, measuredTime;
        ULONG generation, up, closing, opensLost, local, remote, peerNode;
        ULONG live, changes, dropped, invalid, rx, tx, resumes, announces;

        struct {
            ULONG service, instance, node, port;
        } servers[OP8_QRTR_SERVERS];
    } QR_STATS;

    QR_STATS data = {0};
    LARGE_INTEGER t;
    KeQuerySystemTimePrecise(&t);
    if (!QrSessionTime)
        QrSessionTime = (ULONGLONG)t.QuadPart;
    data.version = 1;
    data.sessionTime = QrSessionTime;
    data.measuredTime = (ULONGLONG)t.QuadPart;
    data.generation = Qr.generation;
    data.up = Qr.up;
    data.closing = Qr.closing;
    data.opensLost = Qr.closes;
    data.local = Qr.lcid;
    data.remote = Qr.rcid;
    data.peerNode = Qr.peer_node;
    data.changes = view.changes;
    data.dropped = view.dropped;
    data.invalid = Qr.invalid;
    data.rx = Qr.packets;
    data.tx = Qr.sent;
    data.resumes = Qr.resumes;
    data.announces = Qr.announces;
    for (unsigned i = 0; i < OP8_QRTR_SERVERS; ++i) {
        const struct op8_qrtr_server *r = &view.servers[i];
        if (!r->present)
            continue;
        ULONG ix = data.live++;
        data.servers[ix].service = r->service;
        data.servers[ix].instance = r->instance;
        data.servers[ix].node = r->node;
        data.servers[ix].port = r->port;
    }
    data.size = FIELD_OFFSET(QR_STATS, servers) + data.live * sizeof(data.servers[0]);
    if (NT_SUCCESS(RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, L"QrtrDirectoryV1", REG_BINARY,
                                         &data, data.size))) {
        QrPublished = Qr.changed;
        QrLastPackets = Qr.packets;
        QrLastFrames = Qr.sent;
        QrLastInvalid = Qr.invalid;
        QrLastDrop = view.dropped;
    }
}

VOID QrEnd(VOID)
{
    if (!Qr.emit)
        return;
    Qr.up = false;
    Qr.closing = false;
    Qr.peer_node = 0;
    op8_qrtr_forget(&Qr.directory, 0, true);
    ++Qr.changed;
    QrPublish(TRUE);
}
