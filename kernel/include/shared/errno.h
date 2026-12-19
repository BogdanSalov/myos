/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#ifndef ERRNO_H
#define ERRNO_H

/*
 * Error numbers, shared by the kernel and the programs (the same values as Linux).
 * System calls return -number on error; the C library puts the number in errno
 * and returns -1. strerror() / perror() give the text.
 */

#define EPERM           1   // operation not permitted
#define ENOENT          2   // no such file or directory
#define ESRCH           3   // no such process
#define EINTR           4   // interrupted (Ctrl+C)
#define EIO             5   // input/output error
#define ENXIO           6   // no such address (mmap after the end of a file)
#define E2BIG           7   // argument list too long
#define ENOEXEC         8   // not an executable
#define EBADF           9   // bad file descriptor
#define ECHILD          10  // no child processes
#define EAGAIN          11  // nothing now, try again (non-blocking read)
#define ENOMEM          12  // out of memory
#define EACCES          13  // permission denied
#define EFAULT          14  // bad address
#define EBUSY           16  // in use
#define EEXIST          17  // already exists
#define EXDEV           18  // not on the same filesystem (rename)
#define ENODEV          19  // no such device
#define ENOTDIR         20  // not a directory
#define EISDIR          21  // is a directory
#define EINVAL          22  // invalid argument
#define EMFILE          24  // too many open files
#define ENOTTY          25  // not a terminal
#define EFBIG           27  // file too large (FAT: 4 GB)
#define ENOSPC          28  // no space left on the device
#define ESPIPE          29  // can't seek (pipe, terminal)
#define EROFS           30  // read only filesystem
#define EPIPE           32  // the other end of the pipe is closed
#define ERANGE          34  // result too large (a buffer too small)
#define EDEADLK         35  // the thread would wait for itself (pthread)
#define ENAMETOOLONG    36  // name too long
#define ENOSYS          38  // not implemented
#define ENOTEMPTY       39  // directory not empty
#define ELIBBAD         80  // the program interpreter (dynamic linker) is broken
#define ENOTSOCK        88  // not a socket
#define EDESTADDRREQ    89  // a datagram without a destination (not connected)
#define EPROTOTYPE      91  // protocol wrong for this socket type
#define ENOPROTOOPT     92  // unknown socket option
#define EMSGSIZE        90  // message too long (too many iovecs)
#define EPROTONOSUPPORT 93  // protocol not supported
#define ESOCKTNOSUPPORT 94  // socket type not supported
#define EOPNOTSUPP      95  // operation not supported (on this kind of socket)
#define ENOTSUP         EOPNOTSUPP
#define EAFNOSUPPORT    97  // address family not supported
#define EADDRINUSE      98  // address (socket name, port) already in use
#define EADDRNOTAVAIL   99  // not an address of this machine
#define ENETDOWN        100 // the interface is down
#define ENETUNREACH     101 // no route to that network
#define ECONNABORTED    103 // the connection was aborted here (its listener closed)
#define ECONNRESET      104 // connection reset (the other end went away)
#define ENOBUFS         105 // no buffer space (a queue is full)
#define EISCONN         106 // already connected
#define ENOTCONN        107 // not connected
#define ETIMEDOUT       110 // the time ran out (futex wait)
#define ECONNREFUSED    111 // nobody listens on that name / port
#define EHOSTDOWN       112 // the host doesn't answer ARP
#define EHOSTUNREACH    113 // no route to the host
#define EALREADY        114 // a connect is already in progress
#define EINPROGRESS     115 // non-blocking connect started; poll for POLLOUT, then SO_ERROR
#define ECANCELED       125 // the wait was cancelled (its handle was closed)

#define ERRNO_MAX       4095    // -1 .. -4095 are errors

// Programs (lib/libc/errno.c): the error of the last call that failed, one per
// thread (TLS: %fs, set up by lib/libc/crt/crt0.c)
#ifndef __MYOS_KERNEL__
extern __thread int errno;
#endif
char *strerror(int err);

#endif
