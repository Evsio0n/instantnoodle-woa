/* SPDX-License-Identifier: MIT */
/* The log line of the portable part. */
#include "mdm.h"

void mdm_say(const struct mdm_platform *p, const char *format, ...)
{
    char line[256];
    va_list a;
    va_start(a, format);
    vsnprintf(line, sizeof(line), format, a);
    va_end(a);
    p->say(p->ctx, line);
}
