#include "xcp936.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void)
{
    unsigned char p[2], out[2];
    unsigned valid = 0;
    uint32_t ch;
    for (unsigned i = 0; i <= 0xffff; ++i) {
        p[0] = i >> 8; p[1] = (unsigned char)i;
        ch = 0xffffffffu;
        size_t n = xcp936Decode(p,2,&ch);
        if (!n) { assert(ch == 0xffffffffu); continue; }
        valid += n == 2;
        assert(xcp936Encode(ch,out,2) == n && !memcmp(p,out,n));
        if (n == 2) {
            out[0] = 42;
            assert(!xcp936Encode(ch,out,1) && out[0]==42);
            assert(!xcp936Decode(p,1,&ch));
        }
    }
    assert(valid == 21791);
    assert(!xcp936Decode(NULL,0,&ch) && !xcp936Encode(0x1f600,out,2));
    assert(!xcp936Encode(0xd800,out,2) && !xcp936Encode(0x2014,NULL,2));
    assert(xcp936Encode(0x4e2d,out,2)==2 && out[0]==0xd6 && out[1]==0xd0);
    assert(xcp936Encode(0x20ac,out,2)==1 && out[0]==0x80);
    puts("CP936 PASS: all 65536 byte pairs, 21791 valid double-byte mappings");
    return 0;
}
