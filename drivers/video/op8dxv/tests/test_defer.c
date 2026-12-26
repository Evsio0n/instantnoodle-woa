/* SPDX-License-Identifier: MIT */
/* Compare synchronous and threaded uploads with the newest picture per texture. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "core/defer.h"

#define TEX 8
static uint32_t S = 1;

static uint32_t R(void)
{
    S = S * 1103515245u + 12345u;
    return S >> 16;
}

typedef struct {
    uint32_t Have, Want;
} T; /* picture number in the texture / that a reader must see */

static T tex[TEX];
static QUEUE q;
static int failAt, fails, uploads, stalls, mode;
static uint32_t last;

static int Run(void *c, PIC *p)
{
    uint32_t n;
    (void)c;
    memcpy(&n, p->Req, 4);
    if (n != last + 1) {
        printf("order %u after %u\n", n, last);
        abort();
    }
    last = n;
    if (mode && n % 3 == 0)
        usleep(n % 7 * 40);
    if (failAt && n >= (uint32_t)failAt)
        return 0;
    memcpy(p->Pix, &n, 4);
    return 1;
}

static void Collect(PIC *p)
{
    uint32_t sub, n;
    void *t = q_wait(&q, p, &sub);
    if (t) {
        memcpy(&n, p->Pix, 4);
        ((T *)t)[sub].Have = n;
        ++uploads;
    } else
        ++fails;
    q_free(&q, p);
}

static void Use(void *t)
{
    int i;
    for (i = 0; i < PICS; ++i)
        if (q_wanted(&q, &q.Pic[i], t))
            Collect(&q.Pic[i]);
}

int main(void)
{
    uint32_t round, total = 0;
    for (round = 0; round < 400; ++round) {
        uint32_t n = 0, i, steps = 200;
        S = round * 7919 + 1;
        memset(&q, 0, sizeof q);
        memset(tex, 0, sizeof tex);
        last = 0;
        mode = round % 2;
        failAt = round % 5 == 4 ? 50 : 0;
        fails = uploads = 0;
        q_init(&q, round % 4 != 3, Run, NULL);
        for (i = 0; i < PICS; ++i) {
            q.Pic[i].Req = malloc(4);
            q.Pic[i].Pix = malloc(4);
        }
        for (i = 0; i < steps; ++i) {
            uint32_t a = R() % 10, k = R() % TEX, j;
            if (a < 4) {
                PIC *p = q_get(&q);
                if (!p) {
                    ++stalls;
                    p = q_oldest(&q);
                    Collect(p);
                    p = q_get(&q);
                }
                if (!p)
                    abort();
                ++n;
                memcpy(p->Req, &n, 4);
                p->Shared = (int)(k & 1);
                q_push(&q, p, &tex[0], k);
                tex[k].Want = n;
            } else if (a < 8) {
                for (j = 0; j < PICS; ++j)
                    if (q_wanted(&q, &q.Pic[j], &tex[0]) && q.Pic[j].Sub == k)
                        Collect(&q.Pic[j]);
                if (!failAt && tex[k].Have != tex[k].Want) {
                    printf("round %u step %u texture %u shows %u, wanted %u\n", round, i, k, tex[k].Have, tex[k].Want);
                    return 1;
                }
            } else if (a == 8) {
                Use(NULL);
                for (j = 1; j < TEX; j += 2)
                    if (!failAt && tex[j].Have != tex[j].Want) {
                        printf("shared texture %u stale\n", j);
                        return 1;
                    }
            } else if (R() % 20 == 0) {
                q_idle(&q);
                for (j = 0; j < PICS; ++j)
                    if (q.Pic[j].State == PIC_QUEUED || q.Pic[j].State == PIC_WORK)
                        abort();
            } else if (R() % 20 == 1) {
                q_drop(&q, &tex[0]);
                for (j = 0; j < TEX; ++j)
                    tex[j].Want = tex[j].Have;
            }
        }
        if (R() % 2)
            q_idle(&q);
        q_stop(&q);
        total += n; /* stop with work left: the worker finishes it, nothing hangs */
        Use(&tex[0]);
        for (i = 0; i < TEX && !failAt; ++i)
            if (tex[i].Have != tex[i].Want) {
                printf("end: texture %u stale\n", i);
                return 1;
            }
        if (failAt && n > 60 && !fails) {
            printf("failure not seen\n");
            return 1;
        }
        for (i = 0; i < PICS; ++i) {
            free(q.Pic[i].Req);
            free(q.Pic[i].Pix);
        }
    }
    printf("ok: %u pictures, %d times all slots were waiting\n", total, stalls);
    return 0;
}
