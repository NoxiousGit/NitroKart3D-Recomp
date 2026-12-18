#ifndef HD_ORIGINAL_CLOCK_H
#define HD_ORIGINAL_CLOCK_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
/* RGBA5551: alter only transparent magenta in the clock cell and its gutter. */
static unsigned hd_clean_original_clock(const uint8_t *input, uint8_t *output, size_t size) {
    if (!input || !output || size != 128u * 64u * 2u) return 0;
    memcpy(output,input,size);
    unsigned changed=0;
    for (int y=0;y<45;++y) for (int x=0;x<38;++x) {
        const size_t at=2u*((unsigned)y*128u+(unsigned)x);
        const uint16_t c=(uint16_t)input[at]|(uint16_t)input[at+1]<<8;
        const unsigned r=(c>>11)&31,g=(c>>6)&31,b=(c>>1)&31;
        if ((c&1u) || r<10 || b<10 || (r<g+6) || (b<g+6)) continue;
        int best=1000; uint16_t value=0;
        for (int yy=0;yy<44;++yy) for(int xx=0;xx<37;++xx) {
            int distance=(x>xx?x-xx:xx-x)+(y>yy?y-yy:yy-y);
            if (distance>=best) continue;
            size_t t=2u*((unsigned)yy*128u+(unsigned)xx);
            uint16_t q=(uint16_t)input[t]|(uint16_t)input[t+1]<<8;
            if (!(q&1u)) continue;
            unsigned qr=(q>>11)&31,qg=(q>>6)&31,qb=(q>>1)&31;
            if(qr>=10 && qb>=10 && qr>=qg+6 && qb>=qg+6) continue;
            best=distance;value=q;
        }
        if (best==1000) return 0;
        value&=(uint16_t)~1u; output[at]=(uint8_t)value;output[at+1]=(uint8_t)(value>>8);++changed;
    }
    return changed;
}
#endif
