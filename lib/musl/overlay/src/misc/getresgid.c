#define _GNU_SOURCE
#include <unistd.h>
#include "subject_ids.h"

int getresgid(gid_t *r, gid_t *e, gid_t *s)
{
	*r = *e = *s = subject_gid();
	return 0;
}
