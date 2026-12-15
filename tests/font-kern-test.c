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
    put16(p+26,1); put16(p+28,4);
    put16(p+32,2); put16(p+34,0); put16(p+36,1);
    put16(p+38,8);
}

int main(void) {
    unsigned char data[54], gpos[100];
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
    if(font_ot_get_kerning(&face,1,2)!=-50 ||
       font_ot_get_kerning(&face,1,3)!=30 ||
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
    gpos_header(gpos);
    /* PairPos format 1: xAdvance(first)=-80; placement is not an advance. */
    put16(gpos+46,1); put16(gpos+48,20);
    put16(gpos+50,4); put16(gpos+52,1); put16(gpos+54,1);
    put16(gpos+56,12);
    put16(gpos+58,1); put16(gpos+60,2);
    put16(gpos+62,(unsigned)(unsigned short)-80); put16(gpos+64,5);
    put16(gpos+66,1); put16(gpos+68,1); put16(gpos+70,1);

    memset(&face,0,sizeof(face));
    face.data=gpos; face.size=sizeof(gpos); face.gpos_len=72;
    face.num_glyphs=4;
    if(font_ot_get_kerning(&face,1,2)!=-75 ||
       font_ot_get_kerning(&face,1,3)!=0) {
        fprintf(stderr,"FAIL: GPOS PairPos format 1\n");
        return 1;
    }

    memset(gpos,0,sizeof(gpos));
    gpos_header(gpos);
    /* PairPos format 2: class (1,1) gets an xAdvance of -100. */
    put16(gpos+46,2); put16(gpos+48,48);
    put16(gpos+50,4); put16(gpos+52,0);
    put16(gpos+54,16); put16(gpos+56,24);
    put16(gpos+58,2); put16(gpos+60,2);
    put16(gpos+62,1); put16(gpos+64,1); put16(gpos+66,1); put16(gpos+68,1);
    put16(gpos+70,1); put16(gpos+72,2); put16(gpos+74,1); put16(gpos+76,1);
    put16(gpos+78+3*2,-100);
    put16(gpos+94,1); put16(gpos+96,1); put16(gpos+98,1);
    face.gpos_len=sizeof(gpos);
    if(font_ot_get_kerning(&face,1,2)!=-100 ||
       font_ot_get_kerning(&face,1,3)!=0) {
        fprintf(stderr,"FAIL: GPOS PairPos format 2\n");
        return 1;
    }

    puts("font kern/GPOS tests: passed");
    return 0;
}
