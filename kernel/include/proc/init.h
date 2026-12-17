#ifndef PROC_INIT_H
#define PROC_INIT_H

#define INIT_PID 1      // init: the user program /apps/core/init, adopts the orphans

// pid 1 (kernel/proc/init.c): the last kernel steps, then it becomes the user program
// init (init= on the kernel command line, or the default chain). Never returns
void init_main();
// The executable name (may be in a folder: "core/init") in the apps directories
// (/apps, /mnt/<disk>/apps), the disk of cwd first. Its path goes to out (VFS_PATH_LEN bytes). 0 if not found
int find_in_apps(const char *name, const char *cwd, char *out);

#endif
