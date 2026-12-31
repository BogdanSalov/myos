#include "browser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

static uint64_t monotonic_ms(void) {
    struct timespec t;
    if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}

static int local_read(browser_job_t *j, web_response_t *r) {
    int fd = open(j->location, O_RDONLY | O_NONBLOCK);
    if(fd < 0) { snprintf(j->error, sizeof(j->error), "%s", strerror(errno)); return -1; }
    struct stat st;
    if(fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > WEB_BODY_MAX) {
        close(fd); snprintf(j->error, sizeof(j->error), "Not a regular file or larger than 8 MiB"); return -1;
    }
    r->body = malloc((size_t)st.st_size+1);
    r->mime = strdup("text/html");
    if(!r->body || !r->mime) { close(fd); return -1; }
    while(r->size < (size_t)st.st_size && !__atomic_load_n(&j->cancel, __ATOMIC_ACQUIRE)) {
        ssize_t n = read(fd, r->body+r->size, (size_t)st.st_size-r->size);
        if(n < 0 && errno == EINTR) continue;
        if(n <= 0) break;
        r->size += (size_t)n;
    }
    close(fd);
    if(r->size != (size_t)st.st_size) return -1;
    r->body[r->size] = 0;
    /* No file:// base: local documents cannot request arbitrary local resources. */
    return 0;
}
static void *load(void *arg) {
    browser_job_t *j = arg;
    web_response_t r = {0};
    int rc = j->form?web_session_submit(j->tab->session,j->form,&j->cancel,&r):j->local ? local_read(j, &r) : web_session_fetch(j->tab->session,j->location,&j->cancel,&r);
    web_form_request_free(j->form);j->form=NULL;
    if(rc) {
        if(!j->error[0]) snprintf(j->error, sizeof(j->error), "%s", r.error[0] ? r.error : "Read failed");
    } else if(!__atomic_load_n(&j->cancel, __ATOMIC_ACQUIRE)) {
        int parsed=j->local?web_parse_viewport(&r,NULL,&j->cancel,j->scripting,j->viewport,&j->page):
            web_parse_viewport_progressive(&r,j->tab->session,&j->cancel,j->scripting,j->viewport,&j->page);
        if(parsed) snprintf(j->error, sizeof(j->error), "Unsupported document type or parse failure");
        else {
            j->effective = strdup(j->local ? j->location : r.url);
            j->status = r.status;
            j->success = j->effective != NULL;
            if(!j->success) snprintf(j->error, sizeof(j->error), "Out of memory");
        }
    }
    web_response_free(&r);
    j->ready_ms=monotonic_ms();
    __atomic_store_n(&j->finished, 1, __ATOMIC_RELEASE);
    return NULL;
}
int job_start_request(browser_job_t *j, browser_tab_t *tab, const char *location, int local, int index,int scripting,int viewport,web_form_request_t *form) {
    if(j->active) return -1;
    *j = (browser_job_t){.tab=tab, .local=local, .index=index,.scripting=scripting,.viewport=viewport};
    j->started_ms=monotonic_ms();
    j->location = strdup(location);
    if(!j->location) return -1;
    pthread_attr_t attr;
    if(pthread_attr_init(&attr)) { free(j->location); j->location=NULL; return -1; }
    int rc=pthread_attr_setstacksize(&attr,1024u*1024u);
    j->form=form;
    if(!rc) rc=pthread_create(&j->thread,&attr,load,j);
    pthread_attr_destroy(&attr);
    if(rc) { free(j->location); j->location=NULL;j->form=NULL; return -1; }
    j->active = 1; return 0;
}
int job_start(browser_job_t *j,browser_tab_t *t,const char *url,int local,int index,int js,int viewport){return job_start_request(j,t,url,local,index,js,viewport,NULL);}
/* Only immutable copied URLs and this tab's session are accessed here.
 * The GUI may display the page and read already-published cache entries. */
static void *load_images(void *arg) {
    browser_job_t *j=arg;
    web_session_prefetch(j->tab->session,j->image_requests,j->image_count,&j->cancel);
    j->ready_ms=monotonic_ms();
    __atomic_store_n(&j->finished,1,__ATOMIC_RELEASE);return NULL;
}
int job_start_images(browser_job_t *j,browser_tab_t *t,long status) {
    if(j->active)return -1;
    *j=(browser_job_t){.tab=t,.images=1,.status=status};
    j->started_ms=monotonic_ms();
    for(size_t i=0;i<t->page.count && j->image_count<WEB_RESOURCE_MAX;i++) {
        const char *url=t->page.blocks[i].src;
        if(!url || t->page.blocks[i].pixels.rgba)continue;
        size_t k=0;while(k<j->image_count && strcmp(j->image_requests[k].url,url))k++;
        if(k<j->image_count)continue;
        char *copy=strdup(url);if(!copy)break;
        j->image_requests[j->image_count++]=(web_resource_request_t){copy,WEB_RESOURCE_IMAGE};
    }
    if(!j->image_count){job_clear(j);return 0;}
    pthread_attr_t attr;
    if(pthread_attr_init(&attr)){job_clear(j);return -1;}
    int rc=pthread_attr_setstacksize(&attr,1024u*1024u);
    if(!rc)rc=pthread_create(&j->thread,&attr,load_images,j);
    pthread_attr_destroy(&attr);
    if(rc){job_clear(j);return -1;}
    j->active=1;return 1;
}
int job_finished(const browser_job_t *j) {
    return j->active && __atomic_load_n(&j->finished, __ATOMIC_ACQUIRE);
}
void job_cancel(browser_job_t *j) {
    if(j->active) __atomic_store_n(&j->cancel, 1, __ATOMIC_RELEASE);
}
void job_join(browser_job_t *j) { if(j->active) { pthread_join(j->thread, NULL); j->active=0; } }
void job_clear(browser_job_t *j) {
    job_cancel(j); job_join(j);
    free(j->location);free(j->effective);free(j->next_location);web_form_request_free(j->form);web_form_request_free(j->next_form);
    for(size_t i=0;i<j->image_count;i++)free((void *)j->image_requests[i].url);
    web_page_free(&j->page);
    *j = (browser_job_t){0};
}
