#ifndef SYSCALL_NR_H
#define SYSCALL_NR_H

/*
 * System call numbers, shared by the kernel (kernel/arch/x86_64/syscall.c) and the C library.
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
#define SYS_STAT            4       // stat(path, struct stat *) (shared/sys/stat.h)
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
#define SYS_PREAD64         17      // pread64(fd, buf, n, offset)
#define SYS_PWRITE64        18      // pwrite64(fd, buf, n, offset)
#define SYS_READV           19      // readv(fd, iov, iovcnt) (shared/sys/uio.h)
#define SYS_WRITEV          20      // writev(fd, iov, iovcnt)
#define SYS_ACCESS          21      // access(path, mode): F_OK, R_OK, W_OK, X_OK
#define SYS_PIPE            22      // pipe(int fds[2])
#define SYS_SELECT          23      // select(nfds, rd, wr, ex, timeval *) (shared/sys/select.h)
#define SYS_SCHED_YIELD     24
#define SYS_MREMAP          25      // mremap(old, old_len, new_len, flags): only shrinks
#define SYS_MSYNC           26      // msync(addr, len, flags)
#define SYS_MADVISE         28      // madvise(addr, len, advice): hints (no MADV_DONTNEED)
#define SYS_DUP             32      // dup(fd)
#define SYS_DUP2            33      // dup2(fd, newfd)
#define SYS_PAUSE           34      // pause(): until a handler runs (EINTR)
#define SYS_NANOSLEEP       35      // nanosleep(req, rem)
#define SYS_GETITIMER       36      // getitimer(which, value)
#define SYS_ALARM           37      // alarm(seconds) -> seconds left of the previous one
#define SYS_SETITIMER       38      // setitimer(which, new, old)
#define SYS_GETPID          39
#define SYS_SENDFILE        40      // sendfile(out_fd, in_fd, off_t *offset, count)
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
#define SYS_VFORK           58      // vfork(): fork, the parent waits for exec or exit
#define SYS_EXECVE          59      // execve(path, argv, envp): only returns on error
#define SYS_EXIT            60      // exit(code): the calling thread (the process with its last thread)
#define SYS_WAIT4           61      // wait4(pid, status *, options, rusage *)
#define SYS_KILL            62      // kill(pid, sig): pid < 0 is the process group -pid
#define SYS_UNAME           63      // uname(struct utsname *) (shared/sys/utsname.h)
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
#define SYS_LINK            86      // link(old, new)
#define SYS_SYMLINK         88      // symlink(target, path): filesystems with links (ext4)
#define SYS_READLINK        89      // readlink(path, buf, size)
#define SYS_CHMOD           90      // chmod(path, mode): kept by ext4, asked by nobody
#define SYS_FCHMOD          91
#define SYS_CHOWN           92      // chown(path, uid, gid): only 0 (or -1)
#define SYS_FCHOWN          93
#define SYS_LCHOWN          94
#define SYS_UMASK           95      // umask(mask) -> the old one
#define SYS_GETTIMEOFDAY    96      // gettimeofday(timeval *, timezone *)
#define SYS_GETRLIMIT       97      // getrlimit(resource, rlimit *) (shared/sys/resource.h)
#define SYS_GETRUSAGE       98      // getrusage(who, usage)
#define SYS_SYSINFO         99      // sysinfo(Linux struct sysinfo *)
#define SYS_TIMES           100     // times(struct tms *) -> ticks (100 a second)
#define SYS_SETPGID         109     // setpgid(pid, pgid)
#define SYS_GETPPID         110
#define SYS_GETPGRP         111
#define SYS_SETSID          112     // setsid() -> the new session (= pid)
#define SYS_GETPGID         121     // getpgid(pid)
#define SYS_GETSID          124     // getsid(pid)
#define SYS_RT_SIGPENDING   127     // rt_sigpending(set *, 8)
#define SYS_RT_SIGTIMEDWAIT 128     // rt_sigtimedwait(set *, siginfo *, timeout *, 8)
#define SYS_RT_SIGSUSPEND   130     // rt_sigsuspend(mask *, 8)
#define SYS_SIGALTSTACK     131     // sigaltstack(stack_t *, stack_t *old)
#define SYS_ARCH_PRCTL      158     // arch_prctl(code, addr): ARCH_SET_FS / ARCH_GET_FS (TLS)
#define SYS_SETRLIMIT       160     // setrlimit(resource, rlimit *): only the current values
#define SYS_MOUNT           165     // mount(source, target, fstype, flags, data): flags, data ignored
#define SYS_SYNC            162     // sync()
#define SYS_UMOUNT2         166     // umount2(target, flags): flags must be 0
#define SYS_REBOOT          169     // reboot(LINUX_REBOOT_MAGIC1, MAGIC2, cmd, arg)
#define SYS_GETTID          186     // gettid() -> the id of the calling thread
#define SYS_TKILL           200     // tkill(tid, sig)
#define SYS_FUTEX           202     // futex(uaddr, op, val, timeout, uaddr2, val3)
#define SYS_SCHED_SETAFFINITY 203   // sched_setaffinity(tid, len, mask *)
#define SYS_SCHED_GETAFFINITY 204   // sched_getaffinity(tid, len, mask *) -> bytes written
#define SYS_EPOLL_CREATE    213     // epoll_create(size): size only > 0
#define SYS_GETDENTS64      217     // getdents64(fd, buf, count): struct linux_dirent64 (dirent.h)
#define SYS_SET_TID_ADDRESS 218     // set_tid_address(int *ctid) -> tid: cleared + futex wake at exit
#define SYS_CLOCK_GETTIME   228     // clock_gettime(clock, struct timespec *)
#define SYS_CLOCK_GETRES    229
#define SYS_CLOCK_NANOSLEEP 230     // clock_nanosleep(clock, flags, req, rem): TIMER_ABSTIME
#define SYS_EXIT_GROUP      231     // exit_group(code): the whole process
#define SYS_EPOLL_WAIT      232     // epoll_wait(epfd, events, max, timeout_ms) (kernel/fs/epoll.c)
#define SYS_EPOLL_CTL       233     // epoll_ctl(epfd, op, fd, event)
#define SYS_TGKILL          234     // tgkill(tgid, tid, sig): a signal to one thread
#define SYS_OPENAT          257     // openat(dirfd, path, flags, mode): AT_FDCWD (lib/fcntl.h)
#define SYS_MKDIRAT         258     // mkdirat(dirfd, path, mode)
#define SYS_FCHOWNAT        260     // fchownat(dirfd, path, uid, gid, flags)
#define SYS_NEWFSTATAT      262     // newfstatat(dirfd, path, struct stat *, flags): AT_EMPTY_PATH
#define SYS_UNLINKAT        263     // unlinkat(dirfd, path, flags): AT_REMOVEDIR
#define SYS_RENAMEAT        264     // renameat(olddirfd, old, newdirfd, new)
#define SYS_LINKAT          265     // linkat(olddirfd, old, newdirfd, new, flags)
#define SYS_SYMLINKAT       266     // symlinkat(target, dirfd, path)
#define SYS_READLINKAT      267     // readlinkat(dirfd, path, buf, size)
#define SYS_FCHMODAT        268     // fchmodat(dirfd, path, mode)
#define SYS_FACCESSAT       269     // faccessat(dirfd, path, mode, flags)
#define SYS_PSELECT6        270     // pselect6(nfds, rd, wr, ex, timespec *, {sigmask *, 8} *)
#define SYS_PPOLL           271     // ppoll(fds, nfds, timespec *, sigmask *, 8)
#define SYS_SET_ROBUST_LIST 273     // set_robust_list(head, 24): accepted, not walked at exit
#define SYS_UTIMENSAT       280     // utimensat(dirfd, path or NULL, times[2] or NULL, flags): st_mtime only
#define SYS_EPOLL_PWAIT     281     // epoll_pwait(epfd, events, max, timeout_ms, sigmask *, 8)
#define SYS_TIMERFD_CREATE  283     // timerfd_create(clock, flags) (kernel/fs/eventfd.c)
#define SYS_EVENTFD         284     // eventfd(value)
#define SYS_TIMERFD_SETTIME 286     // timerfd_settime(fd, flags, new, old)
#define SYS_TIMERFD_GETTIME 287     // timerfd_gettime(fd, value)
#define SYS_EVENTFD2        290     // eventfd2(value, flags)
#define SYS_EPOLL_CREATE1   291     // epoll_create1(flags)
#define SYS_DUP3            292     // dup3(fd, newfd, O_CLOEXEC)
#define SYS_PIPE2           293     // pipe2(fds, O_CLOEXEC | O_NONBLOCK)
#define SYS_PREADV          295     // preadv(fd, iov, iovcnt, offset)
#define SYS_PWRITEV         296     // pwritev(fd, iov, iovcnt, offset)
#define SYS_PRLIMIT64       302     // prlimit64(pid, resource, new *, old *)
#define SYS_GETCPU          309     // getcpu(cpu *, node *, NULL)
#define SYS_RENAMEAT2       316     // renameat2(olddirfd, old, newdirfd, new, flags): RENAME_NOREPLACE
#define SYS_GETRANDOM       318     // getrandom(buf, len, flags)
#define SYS_MEMFD_CREATE    319     // memfd_create(name, flags) -> fd
#define SYS_MEMBARRIER      324     // membarrier(cmd, flags, cpu_id)
#define SYS_PREADV2         327     // preadv2(fd, iov, iovcnt, off_lo, off_hi, flags)
#define SYS_PWRITEV2        328     // pwritev2(fd, iov, iovcnt, off_lo, off_hi, flags)
#define SYS_EPOLL_PWAIT2    441     // epoll_pwait2(epfd, events, max, timespec *, sigmask *, 8)

// MyOS only
#define SYS_MYOS_BASE       1000
#define SYS_SPAWN           1000    // spawn(path, args, flags, pgid, envp) -> pid
// Handles (kernel/include/shared/handle.h, kernel/proc/handle.c): 1001-1009 the table and
// waiting, 1010-1029 object types, 1030-1039 the fd <-> handle bridge,
// 1040-1059 processes and threads (kernel/proc/task.c), 1060-1069 kernel services,
// 1070-1079 subjects, 1080-1099 devices for drivers in user space,
// 1100-1109 ports, counters and subscriptions, 1110-1119 processes made step by step
#define SYS_H_CLOSE         1001    // h_close(h)
#define SYS_H_DUPLICATE     1002    // h_duplicate(h, rights) -> h
#define SYS_H_REPLACE       1003    // h_replace(h, rights) -> h (the old one closed)
#define SYS_H_WAIT_ONE      1004    // h_wait_one(h, signals, timeout_ns, uint32_t *observed)
#define SYS_H_WAIT_MANY     1005    // h_wait_many(h_wait_item_t *, count, timeout_ns) -> satisfied
#define SYS_H_SIGNAL        1006    // h_signal(h, clear, set)
#define SYS_EVENT_CREATE    1008    // event_create(flags) -> h
#define SYS_H_SIGNAL_WAIT   1009    // h_signal_wait(h, clear, set, h_wait_item_t *, count, timeout_ns) -> satisfied
#define SYS_TIMER_CREATE    1010    // timer_create(flags) -> h
#define SYS_TIMER_SET       1011    // timer_set(h, deadline_ns, period_ns, flags)
#define SYS_TIMER_CANCEL    1012    // timer_cancel(h)
#define SYS_TIMER_ACK       1013    // timer_ack(h) -> times fired
#define SYS_CHANNEL_CREATE  1014    // channel_create(flags, int out[2])
#define SYS_CHANNEL_WRITE   1015    // channel_write(h, bytes, nbytes, handles, nhandles)
#define SYS_CHANNEL_READ    1016    // channel_read(h, h_channel_read_args_t *)
#define SYS_VMO_CREATE      1017    // vmo_create(size, flags) -> h
#define SYS_VMO_READ        1018    // vmo_read(h, buf, off, len) -> bytes
#define SYS_VMO_WRITE       1019    // vmo_write(h, buf, off, len) -> bytes
#define SYS_VMO_GET_SIZE    1020    // vmo_get_size(h, uint64_t *size)
#define SYS_VMO_MAP         1021    // vmo_map(h, addr, len, prot, flags, off) -> addr
#define SYS_SURFACE_CREATE  1022    // surface_create(vmo, width, height, stride, format) -> h
#define SYS_SURFACE_GET_VMO 1023    // surface_get_vmo(surface, rights) -> VMO handle
#define SYS_VMO_CREATE_CHILD 1025   // vmo_create_child(h, options, off, len) -> h: a copy-on-write copy
#define SYS_VMO_FROM_FD     1026    // vmo_from_fd(fd) -> VMO handle (VMO-backed fd only)
#define SYS_H_FROM_FD       1030    // h_from_fd(fd, rights) -> h (kernel/proc/handle_fd.c)
#define SYS_FD_FROM_H       1031    // fd_from_h(h, flags) -> fd
#define SYS_PROCESS_SELF    1040    // process_self() -> h
#define SYS_THREAD_SELF     1041    // thread_self() -> h
#define SYS_PROCESS_SPAWN   1042    // process_spawn(path, argv, envp, handles, nhandles, flags) -> h
#define SYS_PROCESS_KILL    1043    // process_kill(h)
#define SYS_STARTUP_HANDLES 1046    // startup_handles(int32_t *out, max) -> count
#define SYS_PROCESS_SPAWN_CWD 1047 // process_spawn with a child cwd (struct argument)
#define SYS_CPRNG_DRAW      1050    // cprng_draw(buf, len): random bytes (kernel/drivers/random/random.c)
#define SYS_CPRNG_ADD_ENTROPY 1051  // cprng_add_entropy(buf, len <= 256): mixed into the pool
#define SYS_INPUT_CONNECT   1060    // input_connect(dev, flags, int32_t *out) (kernel/drivers/input/input.c)
#define SYS_NET_CONNECT     1061    // net_connect(kind, flags, int32_t *out) (kernel/net/netctl.c)
// Subjects (kernel/proc/subject.c, handle.h)
#define SYS_SUBJECT_SELF    1070    // subject_self() -> handle
#define SYS_SUBJECT_CREATE  1071    // subject_create(h_subject_args_t *) -> handle
// Devices (shared/device.h; kernel/proc/hwdev.c)
#define SYS_DEVICE_OPEN             1081    // device_open(index, flags) -> h
#define SYS_DEVICE_GET_MMIO         1083    // device_get_mmio(h, resource, flags) -> VMO handle
#define SYS_DEVICE_IO_READ          1084    // device_io_read(h, resource, off, width) -> value
#define SYS_DEVICE_IO_WRITE         1085    // device_io_write(h, resource, off, width, value)
#define SYS_DEVICE_SET_DMA          1086    // device_set_dma(h, on): the device may do DMA
#define SYS_DEVICE_RESET            1087    // device_reset(h)
#define SYS_DEVICE_GET_INTERRUPT    1088    // device_get_interrupt(h, index, flags) -> h
#define SYS_INTERRUPT_SET_CPU       1089    // interrupt_set_cpu(h, cpu)
#define SYS_VMO_CREATE_CONTIGUOUS   1090    // vmo_create_contiguous(dev, size, max_addr) -> VMO handle
#define SYS_DMA_PIN                 1091    // dma_pin(dev, h_dma_pin_args_t *) -> h
#define SYS_DMA_UNPIN               1092    // dma_unpin(h): the device is done with it; closes h
#define SYS_PCI_CONFIG_READ         1093    // pci_config_read(h, off, width) -> value (ENOSYS: not a PCI device)
#define SYS_PCI_CONFIG_WRITE        1094    // pci_config_write(h, off, width, value)
// Ports (kernel/proc/port.c), counters (kernel/proc/counter.c)
#define SYS_PORT_CREATE     1100    // port_create(flags) -> h
#define SYS_PORT_BIND       1101    // port_bind(port, h, key, signals, options)
#define SYS_PORT_UNBIND     1102    // port_unbind(port, h)
#define SYS_PORT_WAIT       1103    // port_wait(port, h_port_packet_t *, max, timeout_ns) -> packets
#define SYS_PORT_QUEUE      1104    // port_queue(port, h_port_packet_t *): key and data
#define SYS_COUNTER_CREATE  1105    // counter_create(value, flags) -> h
#define SYS_COUNTER_ADD     1106    // counter_add(h, n)
#define SYS_COUNTER_TAKE    1107    // counter_take(h, flags, uint64_t *value)
#define SYS_EVENT_SUBSCRIBE 1108    // event_subscribe(event, h, signals, set) (kernel/proc/event.c)
#define SYS_EVENT_UNSUBSCRIBE 1109  // event_unsubscribe(event, h)
// Processes made step by step (handle.h; kernel/proc/task.c, kernel/mm/aspace.c)
#define SYS_PROCESS_CREATE          1110    // process_create(h_process_create_args_t *, int32_t out[2])
#define SYS_ASPACE_MAP              1111    // aspace_map(as, vmo, addr, len, options, off) -> addr
#define SYS_ASPACE_UNMAP            1112    // aspace_unmap(as, addr, len)
#define SYS_ASPACE_PROTECT          1113    // aspace_protect(as, addr, len, prot)
#define SYS_THREAD_CREATE           1114    // thread_create(process) -> h
#define SYS_THREAD_START            1115    // thread_start(h, h_thread_regs_t *)
#define SYS_PROCESS_START           1116    // process_start(h, h_process_start_args_t *)
// What the kernel tells about its objects (object_info.h; kernel/proc/info.c)
#define SYS_OBJECT_QUERY            1120    // object_query(h, topic, buf, size, uint32_t counts[2])
#define SYS_SYSTEM_OPEN             1121    // system_open() -> h
#define SYS_PROCESS_OPEN            1122    // process_open(system, pid) -> h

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
