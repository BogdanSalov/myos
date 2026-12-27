#ifndef LIBSYS_H
#define LIBSYS_H

/*
 * libsys: MyOS's own programming interface (kernel objects behind handles:
 * events, timers, channels, VMOs, processes, threads). One header for all of
 * it; link with libsys.so (static programs: libsys.a). It needs no C library.
 * Overview: README.md, rules of the ABI: lib/libsys/ABI.md
 */
#include <libsys/types.h>
#include <libsys/status.h>
#include <libsys/calls.h>
#include <libsys/device.h>
#include <libsys/svc.h>

#endif
