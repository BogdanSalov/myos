#include <unistd.h>
#include "subject_ids.h"

gid_t getegid(void)
{
	return subject_gid();
}
