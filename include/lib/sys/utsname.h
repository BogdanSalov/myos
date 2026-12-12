#ifndef SYS_UTSNAME_H
#define SYS_UTSNAME_H

/*
 * uname() (Linux 63, shared by the kernel and the C library): Linux layout,
 * 6 fields of 65 bytes
 */
#define UTS_LEN 65

struct utsname {
    char sysname[UTS_LEN];          // "MyOS"
    char nodename[UTS_LEN];         // the host name
    char release[UTS_LEN];
    char version[UTS_LEN];          // build date
    char machine[UTS_LEN];          // "x86_64"
    char domainname[UTS_LEN];
};

#ifndef __MYOS_KERNEL__
int uname(struct utsname *u);
#endif

#endif
