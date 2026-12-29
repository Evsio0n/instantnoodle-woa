/* SPDX-License-Identifier: MIT
 *  Exercise the DDI selector on synthetic words.
 * No system shaders are present in the test data. */
#include <assert.h>
#include <stdint.h>
#include "core/outline.h"
typedef unsigned UINT;
#define ARRAYSIZE(a) (sizeof(a) / sizeof *(a))
#include "glyph-program.inc"
int main(void)
{
    unsigned mock[OP8_OUTLINE_WORDS]={0x10040,OP8_OUTLINE_WORDS};
    const uint64_t tag=Op8ProgramTag(mock,ARRAYSIZE(mock));
    assert(!Op8IsOutline(0,9,2));
    assert(!Op8IsOutline(mock,9,2));
    assert(Op8MatchesProgram(mock,9,2,tag));
    assert(!Op8MatchesProgram(mock,8,2,tag));
    assert(!Op8MatchesProgram(mock,9,1,tag));
    assert(!Op8IsOutline(Op8GlyphProgram,9,2));
    for (unsigned i=0;i<ARRAYSIZE(mock);i++) {
        mock[i]^=1;
        assert(!Op8MatchesProgram(mock,9,2,tag));
        mock[i]^=1;
    }
    const unsigned *p=Op8GlyphProgram;
    assert(p[0]==0x10040 && p[1]==ARRAYSIZE(Op8GlyphProgram));
    unsigned loads=0,conditionals=0,inputs=0,outputs=0;
    for (unsigned i=2;i<p[1];){
        unsigned n=(p[i]>>24)&127,opcode=p[i]&2047;
        assert(n&&n<=p[1]-i);
        loads+=opcode==45;
        conditionals+=opcode==31;
        inputs+=opcode==95;
        outputs+=opcode==103||opcode==101;
        i+=n;
    }
    assert(loads==4&&conditionals==0&&inputs==9&&outputs==2);
    return 0;
}
