/* Theme parameters are independent of the rasterizer. */
#include "decoration.h"

decoration_style_t decoration_style(int active,int flush) {
    decoration_style_t s={
        .bar=active?0x263448:0x303640,
        .border=active?0x7897bc:0x505963,
        .text=active?0xf0f5fc:0xb9c1cc,
        .button=active?0x34455b:0x3b424d,
        .button_hover=active?0x49617e:0x505c6c,
        .close_hover=0xc44553,.accent=active?0x8cbbf5:0x505963,
        .radius=flush?0:8,.shadow_alpha=flush?0:active?104:66
    };
    return s;
}
/* Integer circle coverage at pixel centers; radius bounded by caller. */
int decoration_inset(int radius,int row) {
    if(radius<=0 || row>=radius || row<0) return 0;
    int y=2*(radius-row)-1,x=0;
    while(x<radius) {
        int dx=2*(radius-x)-1;
        if(dx*dx+y*y<=4*radius*radius) break;
        x++;
    }
    return x;
}
unsigned decoration_shadow_alpha(int dx,int dy,int strength) {
    int hi=dx>dy?dx:dy,lo=dx>dy?dy:dx;
    int dist=hi+lo/2;
    if(dist>=SHADOW_RADIUS || strength<=0) return 0;
    int t=SHADOW_RADIUS-dist;
    return (unsigned)(strength*t*t/(SHADOW_RADIUS*SHADOW_RADIUS));
}
