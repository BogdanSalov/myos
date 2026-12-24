#include <unistd.h>
#include "subject_ids.h"

gid_t getgid(void)
{
	return subject_gid();
}
