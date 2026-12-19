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

#include <errno.h>

__thread int errno = 0;     // per thread (lib/libc/crt/crt0.c sets up the TLS block)

static const struct {
    int num;
    char *text;
} errors[] = {
    {0, "Success"},
    {EPERM, "Operation not permitted"},
    {ENOENT, "No such file or directory"},
    {ESRCH, "No such process"},
    {EINTR, "Interrupted"},
    {EIO, "Input/output error"},
    {ENXIO, "No such device or address"},
    {E2BIG, "Argument list too long"},
    {ENOEXEC, "Not an executable"},
    {EBADF, "Bad file descriptor"},
    {ECHILD, "No child processes"},
    {EAGAIN, "Try again"},
    {ENOMEM, "Out of memory"},
    {EACCES, "Permission denied"},
    {EFAULT, "Bad address"},
    {EBUSY, "In use"},
    {EEXIST, "File exists"},
    {ENOTDIR, "Not a directory"},
    {EISDIR, "Is a directory"},
    {EINVAL, "Invalid argument"},
    {EMFILE, "Too many open files"},
    {ENOTTY, "Not a terminal"},
    {ENOSPC, "No space left on device"},
    {ESPIPE, "Illegal seek"},
    {EROFS, "Read-only file system"},
    {ENODEV, "No such device"},
    {EXDEV, "Cross-device link"},
    {EFBIG, "File too large"},
    {EPIPE, "Broken pipe"},
    {ERANGE, "Result too large"},
    {ENAMETOOLONG, "File name too long"},
    {ENOSYS, "Not implemented"},
    {ENOTEMPTY, "Directory not empty"},
    {ELIBBAD, "Accessing a corrupted shared library"},
    {ENOTSOCK, "Not a socket"},
    {EPROTONOSUPPORT, "Protocol not supported"},
    {EOPNOTSUPP, "Operation not supported"},
    {EAFNOSUPPORT, "Address family not supported"},
    {EADDRINUSE, "Address already in use"},
    {ECONNABORTED, "Connection aborted"},
    {ECONNRESET, "Connection reset"},
    {EALREADY, "Operation already in progress"},
    {EINPROGRESS, "Operation now in progress"},
    {EISCONN, "Already connected"},
    {ENOTCONN, "Not connected"},
    {ETIMEDOUT, "Timed out"},
    {EDEADLK, "Resource deadlock avoided"},
    {ECONNREFUSED, "Connection refused"},
    {EDESTADDRREQ, "Destination address required"},
    {EPROTOTYPE, "Protocol wrong type for socket"},
    {ENOPROTOOPT, "Protocol not available"},
    {ESOCKTNOSUPPORT, "Socket type not supported"},
    {EADDRNOTAVAIL, "Cannot assign requested address"},
    {ENETDOWN, "Network is down"},
    {ENETUNREACH, "Network is unreachable"},
    {ENOBUFS, "No buffer space available"},
    {EHOSTDOWN, "Host is down"},
    {EHOSTUNREACH, "No route to host"},
    {ECANCELED, "Operation canceled"},
};

char *strerror(int err) {
    for(unsigned i = 0; i < sizeof(errors) / sizeof(errors[0]); i++)
        if(errors[i].num == err)
            return errors[i].text;
    return "Unknown error";
}
