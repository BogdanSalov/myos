#ifndef STDDEF_H
#define STDDEF_H

#include <types.h>

typedef long ptrdiff_t;

#if __GNUC__ > 3
#define offsetof(type, member) __builtin_offsetof(type, member)
#else
#define offsetof(type, member) ((size_t)( (char *)&(((type *)0)->member) - (char *)0 ))
#endif

#endif
