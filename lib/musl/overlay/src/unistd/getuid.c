#include <unistd.h>
#include "subject_ids.h"

uid_t getuid(void)
{
	return subject_uid();
}
