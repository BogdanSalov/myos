#include <unistd.h>
#include "subject_ids.h"

uid_t geteuid(void)
{
	return subject_uid();
}
