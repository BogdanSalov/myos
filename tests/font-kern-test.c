#include <font_ot.h>
#include <stdio.h>
#include <string.h>

static void put16(unsigned char *p, unsigned v) {
    p[0]=(unsigned char)(v>>8); p[1]=(unsigned char)v;
}
static void put32(unsigned char *p, unsigned v) {
    p[0]=(unsigned char)(v>>24); p[1]=(unsigned char)(v>>16);
    p[2]=(unsigned char)(v>>8); p[3]=(unsigned char)v;
}
static void put_pair(unsigned char *p, unsigned left, unsigned right, int value) {
    put16(p,left); put16(p+2,right); put16(p+4,(unsigned)(unsigned short)value);
}
static void gpos_header(unsigned char *p) {
    put16(p,1); put16(p+2,0);
    put16(p+4,10); put16(p+6,12); put16(p+8,26);
    put16(p+10,0);
    put16(p+12,1);
    put32(p+14,0x6b65726e); put16(p+18,8);
    put16(p+20,0); put16(p+22,1); put16(p+24,0);
    put16(p+26,1); put16(p+28,6);
    put16(p+32,2); put16(p+34,0); put16(p+36,1);
    put16(p+38,14);
}

int main(void) {
    unsigned char data[54], gpos[101];
    unsigned char *gp=gpos+1;
    font_ot_face_t face;
    memset(data,0,sizeof(data));
    memset(&face,0,sizeof(face));

    put16(data+4,0); put16(data+6,2);
    put16(data+8,0); put16(data+10,26); put16(data+12,1);
    put16(data+14,2);
    put_pair(data+22,1,2,-80);
    put_pair(data+28,1,3,30);
    put16(data+34,0); put16(data+36,20); put16(data+38,1);
    put16(data+40,1);
    put_pair(data+48,1,2,30);

    face.data=data; face.size=sizeof(data); face.kern=4;
    face.kern_len=sizeof(data)-4; face.num_glyphs=4;
    font_ot_pair_adjustment_t pair;
    if(font_ot_get_kerning(&face,1,2)!=-50 ||
       font_ot_get_kerning(&face,1,3)!=30 ||
       font_ot_get_pair_adjustment(&face,1,2,&pair)!=FONT_OT_OK ||
       pair.first.x_advance!=-50 || pair.second.x_advance!=0 ||
       font_ot_get_kerning(&face,2,1)!=0 ||
       font_ot_get_kerning(&face,4,1)!=0) {
        fprintf(stderr,"FAIL: legacy kern lookup/summing\n");
        return 1;
    }
    put16(data+38,9);
    if(font_ot_get_kerning(&face,1,2)!=30) {
        fprintf(stderr,"FAIL: legacy kern override\n");
        return 1;
    }

    memset(gpos,0,sizeof(gpos));
    gpos_header(gp);
    /* PairPos format 1: xAdvance(first)=-80; placement is not an advance. */
    put16(gp+46,1); put16(gp+48,26);
    put16(gp+50,7); put16(gp+52,3); put16(gp+54,1);
    put16(gp+56,12);
    put16(gp+58,1); put16(gp+60,2);
    put16(gp+62,3); put16(gp+64,(unsigned)(unsigned short)-2);
    put16(gp+66,(unsigned)(unsigned short)-80);
    put16(gp+68,5); put16(gp+70,7);
    put16(gp+72,1); put16(gp+74,1); put16(gp+76,1);

    memset(&face,0,sizeof(face));
    face.data=gpos; face.size=sizeof(gpos); face.gpos=1; face.gpos_len=78;
    face.num_glyphs=4;
    {
        font_ot_pair_adjustment_t pair;
        if(font_ot_get_pair_adjustment(&face,1,2,&pair)!=FONT_OT_OK ||
           pair.first.x_placement!=3 || pair.first.y_placement!=-2 ||
           pair.first.x_advance!=-80 || pair.second.x_placement!=5 ||
           pair.second.y_placement!=7 ||
           font_ot_get_kerning(&face,1,2)!=-80 ||
           font_ot_get_kerning(&face,1,3)!=0) {
        fprintf(stderr,"FAIL: GPOS PairPos format 1: %d\n", font_ot_get_kerning(&face,1,2));
            return 1;
        }
    }

    {
        unsigned char combined[180];
        memset(combined,0,sizeof(combined));
        memcpy(combined+1,data,sizeof(data));
        memcpy(combined+100,gp,78);
        face.data=combined; face.size=sizeof(combined);
        face.kern=5; face.kern_len=sizeof(data);
        face.gpos=100; face.gpos_len=78;
        if(font_ot_get_kerning(&face,1,2)!=-80 ||
           font_ot_get_kerning(&face,1,3)!=30) {
            fprintf(stderr,"FAIL: GPOS precedence/fallback: pair12=%d pair13=%d\\n", font_ot_get_kerning(&face,1,2), font_ot_get_kerning(&face,1,3));
            return 1;
        }
    }

    memset(gpos,0,sizeof(gpos));
    gpos_header(gp);
    /* PairPos format 2: class (1,1) gets an xAdvance of -100. */
    put16(gp+46,2); put16(gp+48,40);
    put16(gp+50,4); put16(gp+52,0);
    put16(gp+54,24); put16(gp+56,32);
    put16(gp+58,2); put16(gp+60,2);
    put16(gp+62+3*2,-100);
    put16(gp+70,1); put16(gp+72,1); put16(gp+74,1); put16(gp+76,1);
    put16(gp+78,1); put16(gp+80,2); put16(gp+82,1); put16(gp+84,1);
    put16(gp+86,1); put16(gp+88,1); put16(gp+90,1);
    face.data=gpos; face.size=sizeof(gpos); face.gpos=1; face.gpos_len=92;
    if(font_ot_get_kerning(&face,1,2)!=-100 ||
       font_ot_get_kerning(&face,1,3)!=0) {
        fprintf(stderr,"FAIL: GPOS PairPos format 2\n");
        return 1;
    }

    puts("font kern/GPOS tests: passed");
    return 0;
}
