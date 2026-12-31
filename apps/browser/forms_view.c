/* Form controls are native libgui children of the clipped document viewport.
 * No GUI pointer is stored in libweb; each edit updates document-owned state. */
#include "browser.h"
#include <gui_controls.h>
#include <gui_event_route.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define PAD BROWSER_PAD
#define TRACK BROWSER_TRACK
typedef struct {
    browser_view_t *view;
    unsigned id,kind;
    int used,restoring,position,pin_top,pin_origin;
    gui_rect_t document_bounds;
    size_t clip_parent;
    gui_widget_t *widget;
    union {gui_text_field_t field;gui_button_t button;gui_check_box_t check;gui_combo_t combo;} u;
    char option_text[WEB_FORM_OPTIONS_MAX][256];
    const char *option_labels[WEB_FORM_OPTIONS_MAX];
    char text[WEB_FORM_VALUE_MAX+1],label[256],placeholder[256];
} slot_t;
struct browser_forms {
    gui_widget_t clip;
    gui_event_listener_t wheel;
    slot_t *slots[WEB_FORM_MAX];
};
static int wheel(gui_widget_t *w,const gui_event_t *e,unsigned phase,void *data) {
    (void)w;(void)phase;
    if(e->type!=GUI_WHEEL)return 0;
    browser_view_scroll_at(data,e->x,e->y,-e->value*48,0);return 1;
}
static void report(slot_t *s,const char *error) {
    if(s->view->report)s->view->report(error);
}
static int text_kind(unsigned k){return k==WEB_FORM_TEXT||k==WEB_FORM_PASSWORD;}
static void submit(void *data) {
    slot_t *s=data;
    if(!s->view->tab)return;
    if(!text_kind(s->kind)&&web_form_activate(&s->view->tab->page,s->id))return;
    if(s->kind==WEB_FORM_BUTTON||s->kind==WEB_FORM_RESET){
        struct browser_forms *f=s->view->forms;
        for(unsigned n=0;n<WEB_FORM_MAX;n++){
            slot_t *a=f->slots[n];web_form_info_t info;
            if(!a||web_form_info(&s->view->tab->page,a->id,&info))continue;
            if(text_kind(a->kind)){a->restoring=1;gui_text_field_set_text(&a->u.field,info.value);a->restoring=0;}
            else if(a->kind==WEB_FORM_CHECKBOX||a->kind==WEB_FORM_RADIO){a->u.check.checked=info.checked;gui_widget_invalidate(a->widget);}
            else if(a->kind==WEB_FORM_SELECT)gui_combo_set(&a->u.combo,info.selected);
        }
        return;
    }
    char error[160]={0};
    web_form_request_t *r=web_form_prepare(&s->view->tab->page,s->id,error,sizeof(error));
    if(!r){report(s,error[0]?error:"Cannot submit form");return;}
    if(s->view->navigate_form)s->view->navigate_form(r);else web_form_request_free(r);
}
static void changed(void *data) {
    slot_t *s=data;
    if(!s->view->tab || s->restoring)return;
    if(web_form_set(&s->view->tab->page,s->id,s->text,0)){
        web_form_info_t i;
        if(!web_form_info(&s->view->tab->page,s->id,&i)){
            s->restoring=1;gui_text_field_set_text(&s->u.field,i.value);s->restoring=0;
        }
        report(s,"Cannot update field");
    }
}
static void toggled(void *data) {
    slot_t *s=data;
    if(!s->view->tab)return;
    if(web_form_set(&s->view->tab->page,s->id,NULL,s->kind==WEB_FORM_RADIO?1:s->u.check.checked)){
        s->u.check.checked=!s->u.check.checked;
        gui_widget_invalidate(s->widget);report(s,"Cannot update checkbox");
    }
    for(unsigned n=0;n<WEB_FORM_MAX;n++){
        slot_t *a=s->view->forms->slots[n];web_form_info_t i;
        if(a&&(a->kind==WEB_FORM_RADIO||a->kind==WEB_FORM_CHECKBOX)&&!web_form_info(&s->view->tab->page,a->id,&i)){a->u.check.checked=i.checked;gui_widget_invalidate(a->widget);}
    }
}
static void selected(gui_combo_t *combo){
    slot_t *s=combo->data;web_form_info_t i;
    if(web_form_select(&s->view->tab->page,s->id,combo->selected)&&!web_form_info(&s->view->tab->page,s->id,&i)){gui_combo_set(combo,i.selected);report(s,"Cannot change selection");}
}
static void remove_slot(struct browser_forms *f,unsigned i) {
    slot_t *s=f->slots[i];if(!s)return;
    gui_widget_detach(s->widget);explicit_bzero(s->text,sizeof(s->text));free(s);f->slots[i]=NULL;
}
void browser_forms_clear(browser_view_t *v) {
    if(!v->forms)return;
    for(unsigned i=0;i<WEB_FORM_MAX;i++)remove_slot(v->forms,i);
}
void browser_forms_destroy(browser_view_t *v) {
    if(!v->forms)return;
    browser_forms_clear(v);gui_event_unlisten(&v->forms->wheel);
    gui_widget_detach(&v->forms->clip);free(v->forms);v->forms=NULL;
}
static int init(browser_view_t *v) {
    if(v->forms)return 0;
    if(!v->widget.tree)return -1;
    struct browser_forms *f=calloc(1,sizeof(*f));if(!f)return -1;
    gui_widget_init(&f->clip,NULL,(gui_rect_t){0});
    if(gui_widget_attach(&v->widget,&f->clip)){free(f);return -1;}
    if(gui_event_listen(&f->wheel,&v->widget,GUI_EVENT_CAPTURE,wheel,v)){
        gui_widget_detach(&f->clip);free(f);return -1;
    }
    v->forms=f;return 0;
}
static unsigned widget_kind(const web_form_info_t *i) {
    return i->kind;
}
static void style_slot(slot_t *s,const web_form_info_t *i,const web_block_t *b,int zoom){
    const web_box_style_t *box=&b->box;
    int radius=box->corner_mask?box->corners[0]:box->radius;
    int border=box->border_mask?box->border_sides[0]:box->border;
    uint32_t color=box->border_color_mask?box->border_colors[0]:box->border_color;
    if(!box->border_mask&&!box->border){border=1;color=0x969da7;}
    if(!box->border_color_mask&&!box->border_color)color=0x969da7;
    gui_control_skin_t skin={.enabled=1,.radius=(box->corner_mask||box->radius?radius:6)*zoom,.border_width=border*zoom,.pad_left=(box->padding[3]+border)*zoom,.pad_right=(box->padding[1]+border)*zoom,.text_scale=b->scale*zoom,.border=color,.disabled=i->disabled};
    if(!box->padding[3]&&!box->padding[1])skin.pad_left=skin.pad_right=6*zoom;
    if(skin.text_scale<1)skin.text_scale=1;if(skin.text_scale>4)skin.text_scale=4;
    uint32_t bg=b->background==WEB_TRANSPARENT?0xffffff:b->background;
    if(text_kind(s->kind)){s->u.field.skin=skin;s->u.field.background=bg;s->u.field.foreground=b->color;}
    else if(s->kind==WEB_FORM_SELECT){s->u.combo.skin=skin;s->u.combo.background=bg;s->u.combo.foreground=b->color;s->u.combo.disabled=i->disabled;}
    else if(s->kind==WEB_FORM_CHECKBOX||s->kind==WEB_FORM_RADIO){s->u.check.skin=skin;s->u.check.radio=s->kind==WEB_FORM_RADIO;s->u.check.box=bg;s->u.check.foreground=b->color;}
    else{s->u.button.skin=skin;s->u.button.background=b->background==WEB_TRANSPARENT?0xe9edf3:bg;s->u.button.foreground=b->color;s->u.button.disabled=i->disabled||(s->kind!=WEB_FORM_SUBMIT&&s->kind!=WEB_FORM_BUTTON&&s->kind!=WEB_FORM_RESET);}
    gui_widget_invalidate(s->widget);
}
/* A JS-assigned value can exceed maxlength, but the edit buffer must
 * still display it in full. The model enforces maxlength for user edits. */
static size_t field_capacity(const web_form_info_t *info){
    size_t need=strlen(info->value)+1;
    size_t cap=info->capacity>need?info->capacity:need;
    return cap>WEB_FORM_VALUE_MAX+1?WEB_FORM_VALUE_MAX+1:cap;
}
static slot_t *create(browser_view_t *v,const web_form_info_t *i,const web_block_t *b) {
    slot_t *s=calloc(1,sizeof(*s));if(!s)return NULL;
    s->view=v;s->id=i->id;s->kind=widget_kind(i);
    snprintf(s->text,sizeof(s->text),"%s",i->value);
    snprintf(s->label,sizeof(s->label),"%s",i->kind==WEB_FORM_PASSWORD?"********":i->kind==WEB_FORM_TEXT?i->value:i->label);
    snprintf(s->placeholder,sizeof(s->placeholder),"%s",i->placeholder);
    if(text_kind(s->kind)){
        gui_text_field_init(&s->u.field,(gui_rect_t){0},s->text,field_capacity(i),(s->kind==WEB_FORM_PASSWORD?GUI_TEXT_FIELD_PASSWORD:0)|(i->readonly?GUI_TEXT_FIELD_READONLY:0));
        s->u.field.placeholder=s->placeholder;s->u.field.data=s;
        s->u.field.changed=changed;s->u.field.activate=submit;
        s->u.field.background=b->background==WEB_TRANSPARENT?0xffffff:b->background;
        s->u.field.foreground=b->color;s->u.field.border=0x969da7;
        s->u.field.focus_border=0x2563eb;s->u.field.placeholder_color=0x727984;
        s->widget=&s->u.field.widget;
    }else if(s->kind==WEB_FORM_SELECT){
        for(unsigned n=0;n<i->option_count;n++){snprintf(s->option_text[n],sizeof(s->option_text[n]),"%s",i->options[n]);s->option_labels[n]=s->option_text[n];}
        gui_combo_init(&s->u.combo,(gui_rect_t){0},s->option_labels,i->option_count,i->selected,selected,s);
        s->u.combo.background=b->background==WEB_TRANSPARENT?0xffffff:b->background;s->u.combo.foreground=b->color;
        s->widget=&s->u.combo.widget;
    }else if(s->kind==WEB_FORM_CHECKBOX||s->kind==WEB_FORM_RADIO){
        gui_check_box_init(&s->u.check,(gui_rect_t){0},"",i->checked,toggled,s);
        s->u.check.box=0xffffff;s->u.check.foreground=0x525b69;s->u.check.mark=0x2563eb;
        s->widget=&s->u.check.widget;
    }else{
        if(i->kind==WEB_FORM_CHECKBOX)snprintf(s->label,sizeof(s->label),"%s",i->checked?"[x]":"[ ]");
        gui_button_init(&s->u.button,(gui_rect_t){0},s->label,
            b->background==WEB_TRANSPARENT?0xe9edf3:b->background,b->color,0xd5e4fc,submit,s);
        s->u.button.disabled=s->kind!=WEB_FORM_SUBMIT&&s->kind!=WEB_FORM_BUTTON&&s->kind!=WEB_FORM_RESET;
        s->widget=&s->u.button.widget;
    }
    if(gui_widget_attach(&v->forms->clip,s->widget)){free(s);return NULL;}
    return s;
}
void browser_forms_sync(browser_view_t *v) {
    if(!v->tab)return;
    int any=0;
    for(size_t n=0;n<v->tab->layout.count;n++)if(v->tab->page.blocks[v->tab->layout.lines[n].block].control){any=1;break;}
    if(!any){browser_forms_clear(v);return;}
    if(init(v))return;
    struct browser_forms *f=v->forms;
    for(unsigned i=0;i<WEB_FORM_MAX;i++)if(f->slots[i])f->slots[i]->used=0;
    for(size_t n=0;n<v->tab->layout.count;n++){
        const web_line_t *l=&v->tab->layout.lines[n];
        const web_block_t *b=&v->tab->page.blocks[l->block];
        if(!b->control || b->control>WEB_FORM_MAX||b->hidden||b->pointer_none)continue;
        web_form_info_t i;if(web_form_info(&v->tab->page,b->control,&i))continue;
        unsigned index=i.id-1;slot_t *s=f->slots[index];
        if(s && s->kind!=widget_kind(&i)){remove_slot(f,index);s=NULL;}
        if(!s){s=create(v,&i,b);f->slots[index]=s;}
        if(!s)continue;
        style_slot(s,&i,b,v->tab->zoom);
        s->used=1;s->clip_parent=l->clip_parent;s->position=l->position;s->pin_top=l->pin_top;s->pin_origin=l->pin_origin;s->document_bounds=(gui_rect_t){l->x,l->y,l->w,l->h};
        if(s->kind==WEB_FORM_CHECKBOX||s->kind==WEB_FORM_RADIO)s->u.check.checked=i.checked;
        if(s->kind==WEB_FORM_SELECT){
            s->u.combo.count=(int)i.option_count;s->u.combo.selected=i.selected;
            for(unsigned n=0;n<i.option_count;n++){snprintf(s->option_text[n],sizeof(s->option_text[n]),"%s",i.options[n]);s->option_labels[n]=s->option_text[n];}
        }
        if(text_kind(s->kind)){
            s->u.field.capacity=field_capacity(&i);
            s->u.field.flags=(s->kind==WEB_FORM_PASSWORD?GUI_TEXT_FIELD_PASSWORD:0)|((i.readonly||i.disabled)?GUI_TEXT_FIELD_READONLY:0);
        }
        if(text_kind(s->kind)&&strcmp(s->text,i.value)){s->restoring=1;gui_text_field_set_text(&s->u.field,i.value);s->restoring=0;}
    }
    for(unsigned i=0;i<WEB_FORM_MAX;i++)if(f->slots[i]&&!f->slots[i]->used)remove_slot(f,i);
    browser_forms_position(v);
}
void browser_forms_position(browser_view_t *v) {
    if(!v->forms || !v->tab)return;
    int w=v->widget.bounds.w-2*PAD-TRACK,h=v->widget.bounds.h-2*PAD;
    gui_widget_set_bounds(&v->forms->clip,(gui_rect_t){PAD,PAD,w>0?w:0,h>0?h:0});
    for(unsigned n=0;n<WEB_FORM_MAX;n++){
        slot_t *s=v->forms->slots[n];if(!s)continue;
        gui_rect_t r=s->document_bounds;r.y=web_viewport_y(r.y,s->position,s->pin_top,s->pin_origin,v->tab->offset);
        gui_widget_set_bounds(s->widget,r);
        int clip[4]={r.x,r.y,r.w,r.h};web_layout_clip(&v->tab->layout,s->clip_parent,v->tab->offset,clip);
        gui_widget_set_hidden(s->widget,r.y+r.h<=0 || r.y>=h || w<=0 || h<=0||clip[2]!=r.w||clip[3]!=r.h);
    }
}

size_t browser_forms_focus_block(browser_view_t *v){
    if(!v->forms||!v->tab||!v->widget.tree)return SIZE_MAX;
    gui_widget_t *focus=v->widget.tree->focus;
    for(unsigned i=0;i<WEB_FORM_MAX;i++){
        slot_t *s=v->forms->slots[i];if(!s||s->widget!=focus)continue;
        for(size_t k=0;k<v->tab->page.count;k++)if(v->tab->page.blocks[k].control==s->id)return k;
    }
    return SIZE_MAX;
}
