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
} QUEUE;

#define Q_ANY ((void *)1)
int q_init(QUEUE *q, int threaded, int (*run)(void *, PIC *), void *ctx);
PIC *q_get(QUEUE *q);
PIC *q_oldest(QUEUE *q);
void q_push(QUEUE *q, PIC *p, void *tex, uint32_t sub);
int q_wanted(QUEUE *q, PIC *p, void *tex);
void *q_wait(QUEUE *q, PIC *p, uint32_t *sub);
void q_free(QUEUE *q, PIC *p);
void q_drop(QUEUE *q, void *tex);
void q_idle(QUEUE *q);
void q_stop(QUEUE *q);
