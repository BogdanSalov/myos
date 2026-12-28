#include <web.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if(!(x)) { fprintf(stderr,"webtest: line %d: %s\n",__LINE__,#x); return 1; } } while(0)

static int measure(const char *s,int scale,void *ctx) {
    (void)ctx; return (int)strlen(s)*scale;
}

int main(void) {
    CHECK(web_init()==0);
    char *url=web_url("https://example.com/a/b","../next");
    CHECK(url && !strcmp(url,"https://example.com/next"));
    free(url);
    CHECK(!web_url(NULL,"file:///etc/passwd"));
    CHECK(!web_url(NULL,"https://user:pass@example.com/"));
    CHECK(!web_url("https://example.com/","javascript:alert(1)"));

    char html[]="<title>Web Test</title><h1>Heading</h1><p>Hello world</p>"
        "<script>NOT_VISIBLE</script><p hidden>NOT_VISIBLE</p>"
        "<p style='display:none'>NOT_VISIBLE</p><p style='color:red'>Red</p>"
        "<a href='/next'>Link</a><img src='/image.png' alt='Picture'>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1};
    web_page_t page={0};
    CHECK(!web_parse(&r,&page));
    CHECK(page.title && !strcmp(page.title,"Web Test"));
    int heading=0,link=0,image=0,red=0;
    for(size_t i=0;i<page.count;i++) {
        web_block_t *b=&page.blocks[i];
        CHECK(!strstr(b->text,"NOT_VISIBLE"));
        if(!strcmp(b->text,"Heading")) heading=b->scale==2;
        if(!strcmp(b->text,"Link")) link=b->href && !strcmp(b->href,"https://example.com/next");
        if(!strcmp(b->text,"Picture")) image=b->href && !strcmp(b->href,"https://example.com/image.png");
        if(!strcmp(b->text,"Red")) red=b->color==0xff0000;
    }
    CHECK(heading && link && image && red);
    web_layout_t layout={0};
    CHECK(!web_layout(&page,5,measure,NULL,&layout));
    CHECK(layout.count>page.count && !layout.truncated);
    for(size_t i=0;i<layout.count;i++) {
        web_line_t *l=&layout.lines[i];
        CHECK(l->block<page.count && l->length>0);
        CHECK(l->start+l->length<=strlen(page.blocks[l->block].text));
    }
    web_layout_free(&layout); web_page_free(&page);
    /* One red pixel, 24-bit BMP with four-byte row alignment. */
    unsigned char bmp[58]={0x42,0x4d,58,0,0,0,0,0,0,0,54,0,0,0,40,0,0,0,
        1,0,0,0,1,0,0,0,1,0,24,0,0,0,0,0,4,0,0,0,
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,255,0};
    gd_rgba_t pixels={0};
    CHECK(!gd_rgba_decode(bmp,sizeof(bmp),&pixels));
    CHECK(pixels.width==1 && pixels.height==1 && pixels.rgba);
    CHECK(pixels.rgba[0]==255 && pixels.rgba[1]==0 && pixels.rgba[2]==0 && pixels.rgba[3]==255);
    gd_rgba_free(&pixels);
    CHECK(gd_rgba_decode(bmp,3,&pixels)!=0);
    web_shutdown();
    puts("webtest: OK");
    return 0;
}
