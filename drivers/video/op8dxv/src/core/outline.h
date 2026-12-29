/* SPDX-License-Identifier: MIT
 *  large Wi-Fi and person icons disappear on Adreno.
 * Match only the VS 4.0 outline kernel measured on this R23 board ().
 * The digest classifies known input, not a trust boundary. */
#pragma once
#include <stdint.h>

#define OP8_OUTLINE_WORDS 539u
#define OP8_OUTLINE_ID UINT64_C(0xcd479f17fb576042)

static inline uint64_t Op8ProgramTag(const unsigned *words, unsigned count)
{
    const unsigned char *p = (const unsigned char *)words;
    uint64_t h = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < count * 4; ++i)
        h = (h ^ p[i]) * UINT64_C(1099511628211);
    return h;
}

static inline int Op8MatchesProgram(const unsigned *code, unsigned inputs, unsigned outputs, uint64_t expected)
{
    return code && code[0] == 0x10040 && code[1] == OP8_OUTLINE_WORDS && inputs == 9 && outputs == 2 &&
           Op8ProgramTag(code, OP8_OUTLINE_WORDS) == expected;
}

static inline int Op8IsOutline(const unsigned *code, unsigned inputs, unsigned outputs)
{
    return Op8MatchesProgram(code,inputs,outputs,OP8_OUTLINE_ID);
}
