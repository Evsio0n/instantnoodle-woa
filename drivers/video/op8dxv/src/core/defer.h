/* SPDX-License-Identifier: MIT */
#pragma once
/* One queue per decoder. Q_ANY selects every target, NULL selects shared textures. */
#include <stdint.h>
#include <stddef.h>
#ifdef _WIN32
#include <windows.h>

typedef SRWLOCK Q_LOCK;
typedef CONDITION_VARIABLE Q_CV;
typedef HANDLE Q_THREAD;
#else
#include <pthread.h>

typedef pthread_mutex_t Q_LOCK;
typedef pthread_cond_t Q_CV;
typedef pthread_t Q_THREAD;
#endif
enum { PIC_FREE, PIC_QUEUED, PIC_WORK, PIC_READY, PIC_FAILED };

#define PICS 3
#ifdef OP8_DXV_VP9_PAIR
enum { OP8_PAIR_OFF, OP8_PAIR_HIDDEN, OP8_PAIR_VISIBLE };
#endif

typedef struct PIC {
    int State;
    uint32_t Seq;
    void *Tex;
    uint32_t Sub;
    int Shared;
    uint8_t *Req;
    size_t ReqCap;
    uint8_t *Pix;
    size_t PixCap;
    uint32_t Pitch, W, H, TexW, TexH;
#ifdef OP8_VP9_TIMELINE
    /* Published by q_push / q_run, consumed after q_wait. */
    uint64_t posted,ioBegin,ioEnd;
    unsigned hidden;
#ifdef OP8_DXV_DRAW_USE
    unsigned ReadCause; /* Flags only, no handles. */
#endif
#endif
#ifdef OP8_DXV_VP9_PAIR
    /* Written before publication, read
     * only when State is not FREE. No change to the IOCTL layout. */
    int PairRole;
#ifdef OP8_VP9_BATCH
    /* Optional paired output held by its DEC until
     * both slots are released. Pix retains the normal independent storage. */
    uint8_t *BatchView;
#endif
#endif
} PIC;

typedef struct QUEUE {
    Q_LOCK Lock;
    Q_CV Work, Done;
    PIC Pic[PICS];
    uint32_t Seq;
    int Threaded, Quit;
    void *Ctx;
    int (*Run)(void *, PIC *);
    Q_THREAD Thread;
#ifdef OP8_VP9_BATCH
    struct PIC *Held;
    unsigned (*RunBatch)(void *,PIC *,PIC *);
#endif
} QUEUE;

#define Q_ANY ((void *)1)
int q_init(QUEUE *q, int threaded, int (*run)(void *, PIC *), void *ctx);
#ifdef OP8_VP9_BATCH
/* Bit 0/1 = first/second output valid. A result
 * of 4 permits a retry only before any packet went to the device. */
enum { OP8_BATCH_NOT_SENT = 4 };
void q_enable_batch(QUEUE *q,unsigned (*callback)(void *,PIC *,PIC *));
#endif
PIC *q_get(QUEUE *q);
PIC *q_oldest(QUEUE *q);
/* Called by the serialized D3D producer immediately
 * after q_push. Do not wait for newest or skip any codec input. */
PIC *q_previous_uhd(QUEUE *q, const PIC *newest);
#ifdef OP8_DXV_DEFER_VISIBLE
/* Hint only for speculative collection in EndFrame. */
void *q_busy_visible_texture(QUEUE *q, const PIC *prior, const PIC *newest);
#endif
void q_push(QUEUE *q, PIC *p, void *tex, uint32_t sub);
int q_wanted(QUEUE *q, PIC *p, void *tex);
void *q_wait(QUEUE *q, PIC *p, uint32_t *sub);
void q_free(QUEUE *q, PIC *p);
void q_drop(QUEUE *q, void *tex);
void q_idle(QUEUE *q);
void q_stop(QUEUE *q);
