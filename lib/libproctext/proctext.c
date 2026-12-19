/*
 * System information for programs, read from the text files of /proc
 * (the kernel has no binary system calls for it)
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <proctext.h>
#include <dirent.h>

// A whole text file into buf (at most max - 1 bytes): its length, -1 if it can't be read
int read_text(char *path, char *buf, int max) {
    FILE *f = fopen(path, "r");
    if(f == NULL)
        return -1;
    int len = (int) fread(buf, 1, max - 1, f);
    fclose(f);
    buf[len] = 0;
    return len;
}

// Value of the line "key: value" (after the spaces), NULL if there is none
char *text_field(char *text, char *key) {
    int klen = strlen(key);
    char *line = text;
    while(*line) {
        if(strncmp(line, key, klen) == 0 && line[klen] == ':') {
            char *v = line + klen + 1;
            while(*v == ' ')
                v++;
            return v;
        }
        char *nl = strchr(line, '\n');
        if(nl == NULL)
            break;
        line = nl + 1;
    }
    return NULL;
}

uint64_t parse_dec(char **p) {
    uint64_t v = 0;
    while(**p >= '0' && **p <= '9')
        v = v * 10 + (*(*p)++ - '0');
    return v;
}

uint64_t parse_hex(char **p) {
    uint64_t v = 0;
    while(1) {
        char c = **p;
        int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 :
                (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if(d < 0)
            return v;
        v = v * 16 + d;
        (*p)++;
    }
}

// Number of the line "key: number", 0 if there is none
uint64_t text_num(char *text, char *key) {
    char *v = text_field(text, key);
    return v ? parse_dec(&v) : 0;
}

// Text of the line "key: text"
void text_str(char *text, char *key, char *out, int max) {
    char *v = text_field(text, key);
    int n = 0;
    while(v && v[n] && v[n] != '\n' && n < max - 1) {
        out[n] = v[n];
        n++;
    }
    out[n] = 0;
}

int is_number(char *s) {
    if(*s == 0)
        return 0;
    for(; *s; s++)
        if(*s < '0' || *s > '9')
            return 0;
    return 1;
}

// Process ids from the directories of /proc (in order), -1 if /proc is missing
int proc_pids(int *pids, int max) {
    DIR *d = opendir("/proc");
    if(d == NULL)
        return -1;
    struct dirent *e;
    int n = 0;
    while(n < max && (e = readdir(d)) != NULL)
        if(e->d_type == DT_DIR && is_number(e->d_name))
            pids[n++] = atoi(e->d_name);
    closedir(d);
    return n;
}

// System information from /proc/meminfo, /proc/uptime, /proc/video and the directories of /proc
int proc_sysinfo(sysinfo_t *s) {
    static char text[1024];
    static int pids[64];
    memset(s, 0, sizeof(*s));
    if(read_text("/proc/meminfo", text, sizeof(text)) < 0)
        return -1;
    s->mem_installed_kb = text_num(text, "MemInstalled");
    s->mem_total_kb = text_num(text, "MemTotal");
    s->mem_free_kb = text_num(text, "MemFree");
    s->mem_kernel_kb = text_num(text, "KernelArea");
    s->kernel_image_kb = text_num(text, "KernelImage");
    s->kernel_heap_kb = text_num(text, "KernelHeap");
    s->kernel_heap_used_kb = text_num(text, "KernelHeapUsed");
    s->framebuffer_kb = text_num(text, "Framebuffer");
    s->page_size = text_num(text, "PageSize");
    // "12.34 5.67": seconds since boot, seconds the CPU waited
    if(read_text("/proc/uptime", text, sizeof(text)) < 0)
        return -1;
    char *p = text;
    s->uptime_ms = parse_dec(&p) * 1000;
    if(*p == '.') {
        p++;
        s->uptime_ms += parse_dec(&p) * 10;
    }
    while(*p == ' ')
        p++;
    s->idle_ms = parse_dec(&p) * 1000;
    if(*p == '.') {
        p++;
        s->idle_ms += parse_dec(&p) * 10;
    }
    if(read_text("/proc/video", text, sizeof(text)) >= 0) {
        s->screen_width = text_num(text, "Width");
        s->screen_height = text_num(text, "Height");
        s->screen_bpp = text_num(text, "Bpp");
    }
    int n = proc_pids(pids, 64);
    s->nproc = n > 0 ? n : 0;
    s->timer_hz = 1000;
    return 0;
}

// One process from /proc/<pid>/status
int proc_status(int pid, procinfo_t *o) {
    static char text[2048], path[32], word[16];
    snprintf(path, sizeof(path), "/proc/%d/status", pid);
    if(read_text(path, text, sizeof(text)) < 0)
        return -1;
    memset(o, 0, sizeof(*o));
    o->pid = pid;
    o->ppid = text_num(text, "PPid");
    text_str(text, "Name", o->name, sizeof(o->name));
    text_str(text, "Cwd", o->cwd, sizeof(o->cwd));
    text_str(text, "State", word, sizeof(word));
    o->state = (strcmp(word, "stopped") == 0) ? PROC_INFO_STOPPED :
               (strcmp(word, "new") == 0) ? PROC_INFO_NEW : PROC_INFO_RUNNING;
    o->killed = (strcmp(word, "killed") == 0);
    text_str(text, "Type", word, sizeof(word));
    o->kernel = (strcmp(word, "kernel") == 0);
    o->background = (strcmp(word, "background") == 0);
    o->foreground = text_num(text, "Foreground");
    o->open_files = text_num(text, "Files");
    o->cpu_ms = text_num(text, "CpuMs");
    o->start_ms = text_num(text, "StartMs");
    o->image_kb = text_num(text, "Image");
    o->stack_kb = text_num(text, "Stack");
    o->heap_kb = text_num(text, "Heap");
    o->mapped_kb = text_num(text, "Mapped");
    o->kernel_stack_kb = text_num(text, "KernelStack");
    o->pgid = text_num(text, "Pgid");
    o->sid = text_num(text, "Sid");
    text_str(text, "Tty", word, sizeof(word));
    o->tty = strncmp(word, "pts/", 4) == 0 ? atoi(word + 4) : strcmp(word, "ttyS0") == 0 ? 16 : -1;
    o->threads = text_num(text, "Threads");
    o->active_threads = text_num(text, "ThreadsActive");
    o->handles = text_num(text, "Handles");
    o->user_ms = text_num(text, "UserMs");
    o->sys_ms = text_num(text, "SysMs");
    o->sig_pending = text_hex(text, "SigPnd");
    o->sig_blocked = text_hex(text, "SigBlk");
    o->sig_ignored = text_hex(text, "SigIgn");
    o->sig_caught = text_hex(text, "SigCgt");
    return 0;
}

// Value of "key: <hex digits>" (no 0x), 0 if missing
uint64_t text_hex(char *text, char *key) {
    char *v = text_field(text, key);
    return v ? parse_hex(&v) : 0;
}

// All the processes (by pid): their number, -1 if /proc is missing
int proc_list(procinfo_t *list, int max) {
    static int pids[64];
    int n = proc_pids(pids, max < 64 ? max : 64);
    if(n < 0)
        return -1;
    int count = 0;
    for(int i = 0; i < n; i++)
        if(proc_status(pids[i], &list[count]) == 0)
            count++;    // a process that ended meanwhile is skipped
    return count;
}

// Memory map: /proc/memmap lines "base length type name" (hexadecimal, decimal type)
int proc_memmap(memregion_t *list, int max) {
    static char text[4096];
    if(read_text("/proc/memmap", text, sizeof(text)) < 0)
        return -1;
    int n = 0;
    char *p = text;
    while(*p && n < max) {
        list[n].base = parse_hex(&p);
        while(*p == ' ')
            p++;
        list[n].length = parse_hex(&p);
        while(*p == ' ')
            p++;
        list[n].type = (uint32_t) parse_dec(&p);
        list[n].pad = 0;
        n++;
        char *nl = strchr(p, '\n');
        if(nl == NULL)
            break;
        p = nl + 1;
    }
    return n;
}
