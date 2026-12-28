/* Font selection on top of the existing fontd protocol. The registry remains
 * the source of files; FreeType supplies actual family/weight/cmap metadata. */
#include <font.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H
#include <sys/mman.h>
#include <strings.h>
#include <stdlib.h>
#include <limits.h>

static int score(FT_Library library,mx_handle_t vmo,const char *family,unsigned weight,
                 int italic,const uint32_t *required,size_t count) {
    uint64_t size=0; void *mapping=NULL;
    if(mx_vmo_get_size(vmo,&size)!=MX_OK || !size || size>64u*1024u*1024u ||
       mx_vmo_map(vmo,0,0,size,MX_VM_PERM_READ,&mapping)!=MX_OK || !mapping) return -1;
    FT_Face face=NULL;
    int rank=-1;
    if(!FT_New_Memory_Face(library,mapping,(FT_Long)size,0,&face) &&
       FT_IS_SCALABLE(face) && !FT_Select_Charmap(face,FT_ENCODING_UNICODE)) {
        size_t i=0;
        for(;i<count;i++) if(!FT_Get_Char_Index(face,required[i])) break;
        if(i==count) {
            TT_OS2 *os2=FT_Get_Sfnt_Table(face,ft_sfnt_os2);
            unsigned w=os2 && os2->usWeightClass>=1 && os2->usWeightClass<=1000 ?
                os2->usWeightClass : (face->style_flags&FT_STYLE_FLAG_BOLD?700u:400u);
            unsigned distance=w>weight?w-weight:weight-w;
            rank=2000-(int)distance;
            if(!!(face->style_flags&FT_STYLE_FLAG_ITALIC)==!!italic) rank+=2000;
            if(family && face->family_name && !strcasecmp(family,face->family_name)) rank+=5000;
        }
    }
    if(face) FT_Done_Face(face);
    munmap(mapping,(size_t)size); return rank;
}
mx_status_t font_match(font_client_t *client,const char *family,unsigned weight,int italic,
                       const uint32_t *required,size_t count,mx_handle_t *out,font_info_t *info) {
    if(!client || !out || (count && !required) || count>64 || weight>1000) return MX_ERR_INVALID_ARGS;
    *out=MX_HANDLE_INVALID;
    if(!weight) weight=400;
    FT_Library library;
    if(FT_Init_FreeType(&library)) return MX_ERR_NO_MEMORY;
    font_info_t list[FONT_PAGE_SIZE],best_info={0};
    mx_handle_t best=MX_HANDLE_INVALID;
    int best_score=-1;
    mx_status_t result=MX_ERR_NOT_FOUND;
    uint32_t start=0;
    for(unsigned page=0;page<128;page++) {
        uint32_t n=0,total=0,next=0;
        mx_status_t st=font_list(client,start,list,FONT_PAGE_SIZE,&n,&total,&next);
        if(st!=MX_OK) { result=st; break; }
        int gone=0;
        for(uint32_t i=0;i<n;i++) {
            mx_handle_t vmo=MX_HANDLE_INVALID;
            st=font_open(client,list[i].id,&vmo,NULL);
            if(st==MX_ERR_TIMED_OUT || st==MX_ERR_PEER_CLOSED) { result=st; gone=1; break; }
            if(st!=MX_OK) continue;
            int rank=score(library,vmo,family,weight,italic,required,count);
            if(rank>best_score) {
                if(best!=MX_HANDLE_INVALID) mx_handle_close(best);
                best=vmo; best_score=rank; best_info=list[i];
            } else mx_handle_close(vmo);
        }
        if(gone || !n || next<=start || next>=total) break;
        start=next;
    }
    FT_Done_FreeType(library);
    if(best!=MX_HANDLE_INVALID) {
        *out=best; if(info) *info=best_info; return MX_OK;
    }
    return result;
}
