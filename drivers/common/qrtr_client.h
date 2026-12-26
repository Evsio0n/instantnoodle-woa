/* SPDX-License-Identifier: MIT */
/* One connection per DSP driver. Only its transport worker uses the API and token. */
#pragma once
#include "qrtr_api.h"

extern struct qr_api QrApi;
extern ULONG64 QrToken;

NTSTATUS QrConnect(void);
void QrDisconnect(void);

/* The result belongs to the caller and is reused on the next successful lookup. */
struct op8_qrtr_directory {
    struct op8_qrtr_server result;
};
const struct op8_qrtr_server *qr_lookup(struct op8_qrtr_directory *d, bool address, uint32_t a, uint32_t b);

#define op8_qrtr_at(d, n, p)                    qr_lookup((d), true, (n), (p))
#define op8_qrtr_find(d, s, i)                  qr_lookup((d), false, (s), (i))
#define op8_qrtr_server_event(d, a, s, i, n, p) QrApi.update(QrToken, (a), (s), (i), (n), (p))
#define op8_qrtr_forget(d, n, a)                QrApi.forget(QrToken, (n), (a))
