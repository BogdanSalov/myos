#include <unistd.h>

/* No supplementary groups */
int getgroups(int count, gid_t list[])
{
	(void)count;
	(void)list;
	return 0;
}
