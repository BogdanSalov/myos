#include <gui_icon_resource.h>
#include <image.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#define MAX_FILE (4u*1024u*1024u)
#define MAX_DIM 512u
#define CACHE_SIZE 128
static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}
int gui_icon_resource_load(gui_icon_resource_t *out,const char *path) {
    if(!out || !path || out->rgba) { errno=EINVAL; return -1; }
    *out=(gui_icon_resource_t){0};
    FILE *fp=fopen(path,"rb");
    if(!fp) return -1;
    uint8_t *data=NULL;
    int result=-1, error=EINVAL;
    if(fseek(fp,0,SEEK_END)) goto done;
    long n=ftell(fp);
    if(n<24 || (unsigned long)n>MAX_FILE || fseek(fp,0,SEEK_SET)) goto done;
    data=malloc((size_t)n);
    if(!data) { error=ENOMEM; goto done; }
    if(fread(data,1,(size_t)n,fp)!=(size_t)n) { error=EIO; goto done; }
    if(memcmp(data,"\x89PNG\r\n\x1a\n",8) || be32(data+8)!=13 ||
       memcmp(data+12,"IHDR",4) || !be32(data+16) || !be32(data+20) ||
       be32(data+16)>MAX_DIM || be32(data+20)>MAX_DIM) goto done;
    image_t image={0};
    int code=image_decode_png(data,(size_t)n,&image);
    if(code!=IMAGE_OK) { if(code==IMAGE_ENOMEM) error=ENOMEM; goto done; }
    *out=(gui_icon_resource_t){image.width,image.height,image.rgba};
    result=0;
done:
    free(data); fclose(fp);
    if(result<0) errno=error;
    return result;
}
void gui_icon_resource_free(gui_icon_resource_t *s) {
    if(s) { free(s->rgba); *s=(gui_icon_resource_t){0}; }
}
void gui_icon_resource_draw(gui_renderer_t *r,const gui_icon_resource_t *s,gui_rect_t dst) {
    if(s && s->rgba) gui_render_image(r,dst,s->rgba,s->width,
        (gui_rect_t){0,0,(int)s->width,(int)s->height});
}
void gui_icon_resource_draw_tinted(gui_renderer_t *r,const gui_icon_resource_t *s,gui_rect_t dst,uint32_t color) {
    if(s && s->rgba) gui_render_image_mask(r,dst,s->rgba,s->width,s->height,color);
}
static struct { char name[64]; gui_icon_resource_t image; } cache[CACHE_SIZE];
static unsigned replace_slot;
int gui_icon_draw_named(gui_renderer_t *r,const char *name,gui_rect_t dst,uint32_t color) {
    if(!name || !*name || strlen(name)>=sizeof(cache[0].name)) { errno=EINVAL; return -1; }
    for(const char *p=name;*p;p++)
        if(!((*p>='a' && *p<='z') || (*p>='0' && *p<='9') || *p=='-' || *p=='_')) {
            errno=EINVAL; return -1;
        }
    int empty=-1;
    for(int i=0;i<CACHE_SIZE;i++) {
        if(!cache[i].image.rgba) { if(empty<0) empty=i; continue; }
        if(!strcmp(cache[i].name,name)) {
            gui_icon_resource_draw_tinted(r,&cache[i].image,dst,color);
            return 0;
        }
    }
    char path[sizeof(GUI_ICON_RESOURCE_DIR)+64+8];
    snprintf(path,sizeof(path),GUI_ICON_RESOURCE_DIR "/%s.png",name);
    gui_icon_resource_t image={0};
    if(gui_icon_resource_load(&image,path)<0) return -1;
    unsigned i=empty>=0?(unsigned)empty:replace_slot++%CACHE_SIZE;
    /* Tinted draw records its own pixels, so eviction is safe mid-frame. */
    gui_icon_resource_free(&cache[i].image);
    cache[i].image=image; strcpy(cache[i].name,name);
    gui_icon_resource_draw_tinted(r,&cache[i].image,dst,color);
    return 0;
}
