#include <font_ot.h>
#include <stdio.h>
#include <string.h>

static void put32(unsigned char *p, unsigned v) {\n    p[0]=(unsigned char)(v>>24); p[1]=(unsigned char)(v>>16);\n    p[2]=(unsigned char)(v>>8); p[3]=(unsigned char)v;\n}\nstatic void put16(unsigned char *p, unsigned v) {
    p[0]=(unsigned char)(v>>8); p[1]=(unsigned char)v;
}
static void put_pair(unsigned char *p, unsigned left, unsigned right, int value) {
    put16(p,left); put16(p+2,right); put16(p+4,(unsigned)(unsigned short)value);
}

int main(void) {
    unsigned char data[54];
    font_ot_face_t face;
    memset(data,0,sizeof(data));
    memset(&face,0,sizeof(face));

    /* kern v0: two horizontal format-0 subtables. */
    put16(data+4,0); put16(data+6,2);

    /* First subtable: (1,2)=-80, (1,3)=30. */
    put16(data+8,0); put16(data+10,26); put16(data+12,1);
    put16(data+14,2);
    put_pair(data+22,1,2,-80);
    put_pair(data+28,1,3,30);

    /* Second subtable adds +30 to (1,2). */
    put16(data+34,0); put16(data+36,20); put16(data+38,1);
    put16(data+40,1);
    put_pair(data+48,1,2,30);

    face.data=data; face.size=sizeof(data); face.kern=4;
    face.kern_len=sizeof(data)-4; face.num_glyphs=4;

    if(font_ot_get_kerning(&face,1,2)!=-50) {
        fprintf(stderr,"FAIL: summed kerning was %d, expected -50\n",
                font_ot_get_kerning(&face,1,2));
        return 1;
    }
    if(font_ot_get_kerning(&face,1,3)!=30) {
        fprintf(stderr,"FAIL: second pair lookup failed\n");
        return 1;
    }
    if(font_ot_get_kerning(&face,2,1)!=0 ||
       font_ot_get_kerning(&face,4,1)!=0) {
        fprintf(stderr,"FAIL: missing/out-of-range pair must be zero\n");
        return 1;
    }

    /* Override subtable replaces, rather than adds to, prior values. */
    put16(data+38,9);
    if(font_ot_get_kerning(&face,1,2)!=30) {
        fprintf(stderr,"FAIL: override kerning was %d, expected 30\n",
                font_ot_get_kerning(&face,1,2));
        return 1;
    }


    {
        unsigned char gpos[72];
        memset(gpos,0,sizeof(gpos));
        /* GPOS 1.0 -> empty ScriptList, one 'kern' Feature, one type-2 lookup. */
        put16(gpos,1); put16(gpos+2,0);
        put16(gpos+4,10); put16(gpos+6,12); put16(gpos+8,26);
        put16(gpos+10,0); /* ScriptList */
        put16(gpos+12,1); /* FeatureList count */
        put32(gpos+14,0x6b65726e); put16(gpos+18,8);
        put16(gpos+20,0); put16(gpos+22,1); put16(gpos+24,0);
        put16(gpos+26,1); put16(gpos+28,4);
        put16(gpos+32,2); put16(gpos+34,0); put16(gpos+36,1);
        put16(gpos+38,8);
        /* PairPos format 1, xAdvance(first)=-80, xPlacement(second)=+5. */
        put16(gpos+46,1); put16(gpos+48,20);
        put16(gpos+50,4); put16(gpos+52,1); put16(gpos+54,1);
        put16(gpos+56,12);
        put16(gpos+58,1); put16(gpos+60,2);
        put16(gpos+62,(unsigned)(unsigned short)-80);
        put16(gpos+64,5);
        put16(gpos+66,1); put16(gpos+68,1); put16(gpos+70,1);

        memset(&face,0,sizeof(face));
        face.data=gpos; face.size=sizeof(gpos);
        face.gpos=0; face.gpos_len=sizeof(gpos);
        face.num_glyphs=4;
        if(font_ot_get_kerning(&face,1,2)!=-75) {
            fprintf(stderr,"FAIL: GPOS PairPos result was %d, expected -75\\n",
                    font_ot_get_kerning(&face,1,2));
            return 1;
        }
        if(font_ot_get_kerning(&face,1,3)!=0) {
            fprintf(stderr,"FAIL: GPOS missing pair must be zero\\n");
            return 1;
        }
    }

    puts("font kern/GPOS tests: passed");
    return 0;
}
