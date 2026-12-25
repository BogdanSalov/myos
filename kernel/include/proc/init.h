#ifndef PROC_INIT_H
#define PROC_INIT_H

#define INIT_PID 1      // init: the user program /system/core/init, adopts the orphans

// pid 1 (kernel/proc/init.c): the last kernel steps, then it becomes the user program
// init (init= on the kernel command line, or the default chain). Never returns
void init_main();

#endif
