#include <unistd.h>
#include <errno.h>
#include "syscall.h"
#include "libc.h"
#include "subject_ids.h"

/* set*uid, set*gid: a program can't become somebody else, only start programs
 * as them (libauth, mx_spawn_as). Keeping its own ids is allowed */
int __setxid(int nr, int id, int eid, int sid)
{
	int group = nr == SYS_setgid || nr == SYS_setregid || nr == SYS_setresgid;
	int one = nr == SYS_setuid || nr == SYS_setgid;
	int mine = group ? (int)subject_gid() : (int)subject_uid();
	if ((id != -1 && id != mine) ||
	    (!one && ((eid != -1 && eid != mine) || (sid != -1 && sid != mine)))) {
		errno = EPERM;
		return -1;
	}
	return 0;
}
