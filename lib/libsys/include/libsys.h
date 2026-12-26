#ifndef LIBSYS_H
#define LIBSYS_H

/*
 * libsys: MyOS's own programming interface (kernel objects behind handles:
 * events, timers, channels, VMOs, processes, threads). One header for all of
 * it; link with build/libsys/libsys.a. No C library needed (works with the
 * in-tree libc and with musl). README.md (section libsys) has the overview
 */
#include <libsys/types.h>
#include <libsys/status.h>
#include <libsys/calls.h>
#include <libsys/device.h>
#include <libsys/svc.h>

#endif
