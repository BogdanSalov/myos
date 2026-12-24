#define _GNU_SOURCE
#include <unistd.h>
#include "subject_ids.h"

int getresuid(uid_t *r, uid_t *e, uid_t *s)
{
	*r = *e = *s = subject_uid();
	return 0;
}
