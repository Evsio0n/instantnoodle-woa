/* SPDX-License-Identifier: MIT */
/*
 * The few C library pieces the portable files (mhi_host.c, mdm_*.c) use, from
 * the Windows kernel when built for the phone and from the host's C library in tests/.
 */
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _KERNEL_MODE
void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int _vsnprintf(char *, size_t, const char *, va_list);

/* _vsnprintf does not terminate a line that fills the buffer */
static inline int vsnprintf(char *b, size_t n, const char *f, va_list a)
{
    int r = n ? _vsnprintf(b, n - 1, f, a) : -1;
    if (n)
        b[n - 1] = 0;
    return r;
}

#define EINVAL    22
#define EIO       5
#define EBUSY     16
#define ENODEV    19
#define ENOMEM    12
#define ENOTCONN  57
#define ENXIO     6
#define EMSGSIZE  40
#define ETIMEDOUT 60
#define ENOTSUP   45
#else
#include <errno.h>
#include <stdio.h>
#include <string.h>
#endif
/* (one number on both sides for "no such file") */
#define ENOENT_MDM 2

/* (snprintf by its own name: the kernel's _snprintf does not terminate a full buffer) */
static inline int snprintf_mdm(char *b, size_t n, const char *f, ...)
{
    va_list a;
    int r;
    va_start(a, f);
    r = vsnprintf(b, n, f, a);
    va_end(a);
    return r;
}
