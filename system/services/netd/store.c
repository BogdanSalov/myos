/*
 * Files of /config/netd. The VFS is still reached through POSIX calls; this
 * is the one place netd does that, so moving to a VFS service (or a
 * directory handle given at start) touches only this file.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include "netd.h"

long store_read(const char *path, char *buffer, size_t size) {
    if(size == 0)
        return -EINVAL;
    int fd = open(path, O_RDONLY, 0);
    if(fd < 0)
        return -errno;
    size_t used = 0;
    while(used + 1 < size) {
        long n = read(fd, buffer + used, (long) (size - 1 - used));
        if(n < 0) {
            int error = errno;
            close(fd);
            return -error;
        }
        if(n == 0)
            break;
        used += (size_t) n;
    }
    close(fd);
    buffer[used] = 0;
    return (long) used;
}

int store_write(const char *path, const char *data, size_t length, int private_file) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, private_file ? 0600 : 0644);
    if(fd < 0)
        return -errno;
    size_t done = 0;
    int error = 0;
    while(done < length) {
        long n = write(fd, (char *) data + done, (long) (length - done));
        if(n <= 0) {
            error = n < 0 ? -errno : -EIO;
            break;
        }
        done += (size_t) n;
    }
    close(fd);
    if(error < 0)
        fprintf(stderr, "netd: cannot write %s: %s\n", path, strerror(-error));
    return error;
}
