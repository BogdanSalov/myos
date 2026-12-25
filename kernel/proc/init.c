/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

/*
 * The last steps of the kernel in pid 1 (like Linux kernel_init): the kernel
 * tests of the command line, then pid 1 becomes the user program init
 * (/apps/core/init, source apps/init; its configuration is /config/init.cfg),
 * which starts everything else.
 *
 * Which program, only from the apps folders (the system programs are in
 * apps/core): init=<path> on the kernel command line (a name is looked for in
 * apps/core, then apps: init=sh), then core/init, then sh (a shell when init is
 * broken). Each in /apps of the root disk, then /mnt/<disk>/apps. None: panic.
 *
 * What it gets, like Linux: argv[0] is its path, then the words of the command
 * line the kernel doesn't know ("autotest", "single") and every word after "--";
 * unknown name=value words are added to its environment.
 */

#include <proc/spinlock.h>
#include <boot_info.h>
#include <arch/x86_64/timer.h>
#include <arch/x86_64/hal.h>
#include <fs/vfs.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <proc/proc.h>
#include <proc/init.h>
#include <drivers/io.h>
#include <panic.h>
#include <kmsg.h>
#include <myos_paths.h>

#define APPS_DIR        "apps"  // programs: /apps, /mnt/<disk>/apps
#define INIT_MAX_ARGS   16

// The parameters of the kernel itself: they don't go to init
static const char *kernel_params[] = {
    "root", "loglevel", "debug", "quiet", "noapic", "clocksource", "timer",
    "nowatchdog", "crashtest", "init", "nosmp", "maxcpus", "noirqbalance", "ip", "gw", "bootdebug", "x2apic", "nox2apic", "nousb", "usbhid", "wifi_country", "hda_route", "hda_test_tone", "random.trust_cpu", NULL
};

// What is started when init= names nothing that works (in the apps folders)
static const char *default_inits[] = { "core/init", "sh" };

/**
 * Hard disks (IDE, SATA, NVMe) are searched before the floppies
 */
static int is_hard_disk(const char *name) {
    return (name[0] == 'h' && name[1] == 'd') || (name[0] == 's' && name[1] == 'd') ||
           strncmp(name, "nvme", 4) == 0;
}

/**
 * Looks for a program in the apps directories: the disk of cwd first (inside
 * /mnt/<disk>), then /apps of the root filesystem, then /mnt/<disk>/apps of the
 * hard disks and of the other disks. name may be in a folder of apps
 * ("core/init"). The path goes to out (VFS_PATH_LEN bytes)
 */
int find_in_apps(const char *name, const char *cwd, char *out) {
    if(name[0] == '/' || name[0] == '.' || name[0] == 0 || strlen(name) > 64)
        return 0;
    for(const char *c = name; *c; c++)
        if(c[0] == '.' && c[1] == '.')
            return 0;   // stays inside the apps folders
    char first[32] = "";
    if(strncmp(cwd, "/mnt/", 5) == 0) {
        int len = 0;
        while(cwd[5 + len] && cwd[5 + len] != '/' && len < 31)
            len++;
        memcpy(first, cwd + 5, len);
        first[len] = 0;
        snprintf(out, VFS_PATH_LEN, "/mnt/%s/%s/%s", first, APPS_DIR, name);
        if(first[0] && vfs_type(out) == FS_FILE)
            return 1;
    }
    snprintf(out, VFS_PATH_LEN, "/%s/%s", APPS_DIR, name);
    if(vfs_type(out) == FS_FILE)
        return 1;
    vfs_dirent_t e;
    for(int pass = 0; pass < 2; pass++) {
        for(int i = 0; vfs_readdir("/mnt", i, &e) == 1; i++) {
            if(is_hard_disk(e.name) != (pass == 0) || strcmp(e.name, first) == 0 || strlen(e.name) > 31)
                continue;   // hard disks in the first pass
            snprintf(out, VFS_PATH_LEN, "/mnt/%s/%s/%s", e.name, APPS_DIR, name);
            if(vfs_type(out) == FS_FILE)
                return 1;
        }
    }
    return 0;
}

static int is_kernel_param(const char *w, int len) {
    for(int i = 0; kernel_params[i]; i++) {
        int k = strlen((char *) kernel_params[i]);
        if(strncmp((char *) w, (char *) kernel_params[i], k) == 0 && (len == k || w[k] == '='))
            return 1;
    }
    return 0;
}

// The words of the command line for init (args[0] is set for each try)
static char cmd_copy[sizeof(((boot_info_t *) 0)->cmdline)];
static char *init_args[INIT_MAX_ARGS];
static int init_lens[INIT_MAX_ARGS];
static int init_argc;
static char init_env[PROC_ENV_SIZE];

/**
 * Splits the kernel command line: the words for init's argv and its environment
 */
static void init_cmdline() {
    static const char base_env[] = "PATH=" MYOS_PATH "\0HOME=/\0SHELL=" MYOS_SH "\0TERM=myos\0";
    int env_len = sizeof(base_env) - 1;
    memcpy(init_env, base_env, env_len);
    strncpy(cmd_copy, get_boot_info()->cmdline, sizeof(cmd_copy) - 1);
    init_argc = 1;
    int after_dashes = 0;
    char *s = cmd_copy;
    while(*s) {
        while(*s == ' ')
            s++;
        if(*s == 0)
            break;
        char *w = s;
        while(*s && *s != ' ')
            s++;
        int len = s - w;
        if(*s)
            *s++ = 0;
        if(!after_dashes && strcmp(w, "--") == 0) {
            after_dashes = 1;
            continue;
        }
        if(!after_dashes && is_kernel_param(w, len))
            continue;
        if(!after_dashes && strchr(w, '=')) {
            if(env_len + len + 2 <= (int) sizeof(init_env)) {
                memcpy(init_env + env_len, w, len + 1);
                env_len += len + 1;
            }
            continue;
        }
        if(init_argc < INIT_MAX_ARGS) {
            init_args[init_argc] = w;
            init_lens[init_argc++] = len;
        }
    }
    init_env[env_len] = 0;
}

/**
 * pid 1 becomes the program path: returns only if it couldn't (-errno)
 */
static int try_init(char *path) {
    if(vfs_type(path) != FS_FILE)
        return -ENOENT;
    printk(KERN_INFO "init: starting %s\n", path);
    init_args[0] = path;
    init_lens[0] = strlen(path);
    int err = proc_exec_init(path, init_args, init_lens, init_argc, init_env);
    printk(KERN_ERR "init: %s could not start (error %d)\n", path, err);
    return err;
}

static void start_init() {
    static char path[VFS_PATH_LEN], want[VFS_PATH_LEN];
    init_cmdline();
    if(cmdline_get("init", want, sizeof(want)) && want[0]) {
        int err = -ENOENT;
        static char core[VFS_PATH_LEN];
        snprintf(core, sizeof(core), "core/%s", want);
        if(want[0] == '/')
            err = try_init(want);
        else if(find_in_apps(core, "/", path) || find_in_apps(want, "/", path))
            err = try_init(path);
        printk(KERN_ERR "init=%s failed (error %d): trying the default ones\n", want, err);
    }
    for(unsigned i = 0; i < sizeof(default_inits) / sizeof(default_inits[0]); i++)
        if(find_in_apps(default_inits[i], "/", path))
            try_init(path);
    panic("No working init found (/apps/core/init): try init=<program> on the kernel command line");
}

// Uses about 1KB of kernel stack per call (kernel command line crashtest=stack)
static int __attribute__((noinline)) stack_eater(int n) {
    volatile char buf[1024];
    buf[0] = (char) n;
    if(n < 0)
        return 0;
    return stack_eater(n + 1) + buf[0];
}

void init_main() {
    char flag[16];
    watchdog_start();
    // Test of the watchdog: the CPU stays with the interrupts off
    if(cmdline_get("crashtest", flag, sizeof(flag)) && strcmp(flag, "lockup") == 0) {
        disable_int();
        while(1);
    }
    // Test of the guard pages: a kernel stack overflow must stop with a clear message
    if(cmdline_get("crashtest", flag, sizeof(flag)) && strcmp(flag, "stack") == 0)
        stack_eater(0);
    // Test of the lock checks: a lock taken twice by the same CPU (on SMP a
    // deadlock) must stop with the name of the lock and where it was taken
    if(cmdline_get("crashtest", flag, sizeof(flag)) && strcmp(flag, "spinlock") == 0) {
        static spinlock_t test_lock = SPINLOCK_INIT("crashtest");
        uint64_t f = spin_lock_irqsave(&test_lock);
        spin_lock_irqsave(&test_lock);
        spin_unlock_irqrestore(&test_lock, f);
    }
    start_init();
}
