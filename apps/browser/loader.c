#include "browser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

static int local_read(browser_job_t *j, web_response_t *r) {
    int fd = open(j->location, O_RDONLY | O_NONBLOCK);
    if(fd < 0) { snprintf(j->error, sizeof(j->error), "%s", strerror(errno)); return -1; }
    struct stat st;
    if(fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > WEB_BODY_MAX) {
        close(fd); snprintf(j->error, sizeof(j->error), "Not a regular file or larger than 2 MiB"); return -1;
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
static int load_resource(const char *base,const char *url,void *ctx,web_response_t *r) {
    browser_job_t *j=ctx;
    return web_fetch_resource(base,url,&j->cancel,r);
}
static void *load(void *arg) {
    browser_job_t *j = arg;
    web_response_t r = {0};
    int rc = j->local ? local_read(j, &r) : web_fetch(j->location, &j->cancel, &r);
    if(rc) {
        if(!j->error[0]) snprintf(j->error, sizeof(j->error), "%s", r.error[0] ? r.error : "Read failed");
    } else if(!__atomic_load_n(&j->cancel, __ATOMIC_ACQUIRE)) {
        if(web_parse_resources(&r,j->local?NULL:load_resource,j,&j->page)) snprintf(j->error, sizeof(j->error), "Unsupported document type or parse failure");
        else {
            j->effective = strdup(j->local ? j->location : r.url);
            j->status = r.status;
            j->success = j->effective != NULL;
            if(!j->success) snprintf(j->error, sizeof(j->error), "Out of memory");
        }
    }
    web_response_free(&r);
    __atomic_store_n(&j->finished, 1, __ATOMIC_RELEASE);
    return NULL;
}
int job_start(browser_job_t *j, browser_tab_t *tab, const char *location, int local, int index) {
    if(j->active) return -1;
    *j = (browser_job_t){.tab=tab, .local=local, .index=index};
    j->location = strdup(location);
    if(!j->location) return -1;
    if(pthread_create(&j->thread, NULL, load, j)) { free(j->location); j->location=NULL; return -1; }
    j->active = 1; return 0;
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
    free(j->location); free(j->effective); web_page_free(&j->page);
    *j = (browser_job_t){0};
}
