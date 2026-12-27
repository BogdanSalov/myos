#ifndef PROC_PORT_H
#define PROC_PORT_H

#include <types.h>
#include <proc/kobject.h>

/*
 * Ports (kernel/include/shared/handle.h for programs, kernel/proc/port.c): objects are
 * bound to a port once, the port collects those that became ready. These are
 * the calls inside the kernel; the h_port_* system calls and epoll
 * (kernel/fs/epoll.c) only check their arguments and call them. The caller holds a
 * reference to the port and to the object.
 */
typedef struct port port_t;     // starts with its kobject_t

port_t *port_new(void);         // one reference, NULL: no memory

// A binding of a port is known by its object, owner and id
typedef struct port_watch {
    const void *owner;          // the process whose handle id is (closing the handle unbinds);
                                // NULL: id is only a name (epoll: the descriptor)
    int id;
    uint32_t signals;
    uint32_t options;           // H_PORT_ONCE, H_PORT_EDGE
    uint64_t key;
} port_watch_t;

#define PORT_ADD        1       // -EEXIST if it is there
#define PORT_MODIFY     2       // -ENOENT if it isn't
#define PORT_SET        (PORT_ADD | PORT_MODIFY)
// -ELOOP: the object is a port (or a file of one) that watches p, or too many in a row
int port_bind(port_t *p, kobject_t *o, const port_watch_t *w, int how);
int port_unbind(port_t *p, kobject_t *o, const void *owner, int id);    // -ENOENT
// Up to max packets: how many, -ETIMEDOUT, -EINTR, -ECANCELED (the port was closed)
int port_wait(port_t *p, h_port_packet_t *out, int max, int64_t timeout_ns);
// The port that o is, or that is behind the file o; NULL: none
port_t *port_behind(kobject_t *o);
int port_queue(port_t *p, uint64_t key, const uint64_t data[2]);        // -EAGAIN: full

uint64_t sys_port_create(uint64_t flags);
uint64_t sys_port_bind(uint64_t port, uint64_t h, uint64_t key, uint64_t signals, uint64_t options);
uint64_t sys_port_unbind(uint64_t port, uint64_t h);
uint64_t sys_port_wait(uint64_t port, uint64_t packets, uint64_t max, uint64_t timeout);
uint64_t sys_port_queue(uint64_t port, uint64_t packet);

#endif
