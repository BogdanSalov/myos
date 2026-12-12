#ifndef SYSCALL_NR_H
#define SYSCALL_NR_H

/*
 * System call numbers, shared by the kernel (hal/syscall.c) and the C library.
 *
 * The x86_64 Linux ABI: the syscall instruction, rax = number (the Linux x86_64
 * numbers, arch/x86/entry/syscalls/syscall_64.tbl), arguments in rdi, rsi, rdx,
 * r10, r8, r9, result in rax, -errno (-1 .. -4095) on error. rcx and r11 are
 * changed by the instruction (the return address and rflags); every other
 * register is kept. A call with the Linux number has the Linux arguments and
 * meaning (what is not supported gives an error, never another meaning).
 *
 * Calls MyOS has and Linux doesn't are from SYS_MYOS_BASE (1000) up, so the
 * Linux numbers stay free. Not listed: -ENOSYS.
 */

#define SYS_READ            0       // read(fd, buf, n)
#define SYS_WRITE           1       // write(fd, buf, n)
#define SYS_OPEN            2       // open(path, flags, mode) -> fd (lib/fcntl.h)
#define SYS_CLOSE           3       // close(fd)
#define SYS_STAT            4       // stat(path, struct stat *) (lib/sys/stat.h)
#define SYS_FSTAT           5       // fstat(fd, struct stat *)
#define SYS_LSTAT           6       // lstat(path, struct stat *): = stat (no symbolic links)
#define SYS_POLL            7       // poll(fds, nfds, timeout_ms)
#define SYS_LSEEK           8       // lseek(fd, offset, whence) -> new offset
#define SYS_MMAP            9       // mmap(addr, len, prot, flags, fd, offset)
#define SYS_MPROTECT        10      // mprotect(addr, len, prot)
#define SYS_MUNMAP          11      // munmap(addr, len)
#define SYS_BRK             12      // brk(addr) -> the break (the old one if it can't move)
#define SYS_RT_SIGACTION    13      // rt_sigaction(sig, act, oldact, 8): struct k_sigaction (signal.h)
#define SYS_RT_SIGPROCMASK  14      // rt_sigprocmask(how, set *, oldset *, 8)
#define SYS_RT_SIGRETURN    15      // rt_sigreturn(): only from the restorer of a handler
#define SYS_IOCTL           16      // ioctl(fd, request, arg)
#define SYS_ACCESS          21      // access(path, mode): F_OK, R_OK, W_OK, X_OK
#define SYS_PIPE            22      // pipe(int fds[2])
#define SYS_SCHED_YIELD     24
#define SYS_MSYNC           26      // msync(addr, len, flags)
#define SYS_DUP             32      // dup(fd)
#define SYS_DUP2            33      // dup2(fd, newfd)
#define SYS_NANOSLEEP       35      // nanosleep(req, rem)
#define SYS_GETITIMER       36      // getitimer(which, value)
#define SYS_ALARM           37      // alarm(seconds) -> seconds left of the previous one
#define SYS_SETITIMER       38      // setitimer(which, new, old)
#define SYS_GETPID          39
#define SYS_SOCKET          41      // socket(domain, type, protocol)
#define SYS_CONNECT         42      // connect(fd, addr, len)
#define SYS_ACCEPT          43      // accept(fd, addr, len *)
#define SYS_SENDTO          44      // sendto(fd, buf, len, flags, addr, alen)
#define SYS_RECVFROM        45      // recvfrom(fd, buf, len, flags, addr, alen *)
#define SYS_SENDMSG         46      // sendmsg(fd, msghdr *, flags): SCM_RIGHTS
#define SYS_RECVMSG         47      // recvmsg(fd, msghdr *, flags)
#define SYS_SHUTDOWN        48      // shutdown(fd, how)
#define SYS_BIND            49      // bind(fd, addr, len)
#define SYS_LISTEN          50      // listen(fd, backlog)
#define SYS_GETSOCKNAME     51      // getsockname(fd, addr, alen *)
#define SYS_GETPEERNAME     52      // getpeername(fd, addr, alen *)
#define SYS_SOCKETPAIR      53      // socketpair(domain, type, protocol, sv[2])
#define SYS_SETSOCKOPT      54      // setsockopt(fd, level, name, val, len)
#define SYS_GETSOCKOPT      55      // getsockopt(fd, level, name, val, len *)
#define SYS_CLONE           56      // clone(flags, stack, ptid, ctid, tls): a thread or fork (lib/sched.h)
#define SYS_FORK            57      // fork() -> child's pid, 0 in the child
#define SYS_EXECVE          59      // execve(path, argv, envp): only returns on error
#define SYS_EXIT            60      // exit(code): the calling thread (the process with its last thread)
#define SYS_WAIT4           61      // wait4(pid, status *, options, rusage *)
#define SYS_KILL            62      // kill(pid, sig): pid < 0 is the process group -pid
#define SYS_FCNTL           72      // fcntl(fd, cmd, arg)
#define SYS_FSYNC           74      // fsync(fd)
#define SYS_FDATASYNC       75      // fdatasync(fd)
#define SYS_TRUNCATE        76      // truncate(path, length)
#define SYS_FTRUNCATE       77      // ftruncate(fd, size)
#define SYS_GETCWD          79      // getcwd(buf, size) -> length with the 0
#define SYS_CHDIR           80      // chdir(path)
#define SYS_FCHDIR          81      // fchdir(fd): an open directory
#define SYS_RENAME          82      // rename(old, new)
#define SYS_MKDIR           83      // mkdir(path, mode)
#define SYS_RMDIR           84      // rmdir(path)
#define SYS_CREAT           85      // creat(path, mode)
#define SYS_UNLINK          87      // unlink(path)
#define SYS_GETRUSAGE       98      // getrusage(who, usage)
#define SYS_SETPGID         109     // setpgid(pid, pgid)
#define SYS_GETPPID         110
#define SYS_GETPGRP         111
#define SYS_SETSID          112     // setsid() -> the new session (= pid)
#define SYS_GETPGID         121     // getpgid(pid)
#define SYS_GETSID          124     // getsid(pid)
#define SYS_ARCH_PRCTL      158     // arch_prctl(code, addr): ARCH_SET_FS / ARCH_GET_FS (TLS)
#define SYS_MOUNT           165     // mount(source, target, fstype, flags, data): flags, data ignored
#define SYS_UMOUNT2         166     // umount2(target, flags): flags must be 0
#define SYS_REBOOT          169     // reboot(LINUX_REBOOT_MAGIC1, MAGIC2, cmd, arg)
#define SYS_GETTID          186     // gettid() -> the id of the calling thread
#define SYS_TKILL           200     // tkill(tid, sig)
#define SYS_FUTEX           202     // futex(uaddr, op, val, timeout, uaddr2, val3)
#define SYS_SCHED_SETAFFINITY 203   // sched_setaffinity(tid, len, mask *)
#define SYS_SCHED_GETAFFINITY 204   // sched_getaffinity(tid, len, mask *) -> bytes written
#define SYS_GETDENTS64      217     // getdents64(fd, buf, count): struct linux_dirent64 (dirent.h)
#define SYS_SET_TID_ADDRESS 218     // set_tid_address(int *ctid) -> tid: cleared + futex wake at exit
#define SYS_CLOCK_GETTIME   228     // clock_gettime(clock, struct timespec *)
#define SYS_CLOCK_GETRES    229
#define SYS_EXIT_GROUP      231     // exit_group(code): the whole process
#define SYS_TGKILL          234     // tgkill(tgid, tid, sig): a signal to one thread
#define SYS_OPENAT          257     // openat(dirfd, path, flags, mode): AT_FDCWD (lib/fcntl.h)
#define SYS_MKDIRAT         258     // mkdirat(dirfd, path, mode)
#define SYS_NEWFSTATAT      262     // newfstatat(dirfd, path, struct stat *, flags): AT_EMPTY_PATH
#define SYS_UNLINKAT        263     // unlinkat(dirfd, path, flags): AT_REMOVEDIR
#define SYS_RENAMEAT        264     // renameat(olddirfd, old, newdirfd, new)
#define SYS_FACCESSAT       269     // faccessat(dirfd, path, mode, flags)
#define SYS_GETCPU          309     // getcpu(cpu *, node *, NULL)
#define SYS_RENAMEAT2       316     // renameat2(olddirfd, old, newdirfd, new, flags): RENAME_NOREPLACE

// MyOS only
#define SYS_MYOS_BASE       1000
#define SYS_SPAWN           1000    // spawn(path, args, flags, pgid, envp) -> pid

// reboot()
#define LINUX_REBOOT_MAGIC1         0xfee1dead
#define LINUX_REBOOT_MAGIC2         672274793
#define LINUX_REBOOT_CMD_RESTART    0x01234567
#define LINUX_REBOOT_CMD_POWER_OFF  0x4321FEDC
#define LINUX_REBOOT_CMD_HALT       0xCDEF0123

// arch_prctl codes (the Linux values: the C library of musl uses ARCH_SET_FS)
#define ARCH_SET_FS     0x1002
#define ARCH_GET_FS     0x1003

#endif
