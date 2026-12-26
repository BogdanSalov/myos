#ifndef LIBCXX_COMPAT_FUTEX_H
#define LIBCXX_COMPAT_FUTEX_H

// libc++ (atomic.cpp) wants the header of Linux for the FUTEX_* values; MyOS has the
// same ones. Only for building libc++, programs don't see this directory
#include "../../../../kernel/include/shared/futex.h"

#endif
