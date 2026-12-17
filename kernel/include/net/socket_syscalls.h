#ifndef NET_SOCKET_SYSCALLS_H
#define NET_SOCKET_SYSCALLS_H

#include <types.h>

/*
 * Socket system calls (kernel/net/socket_syscalls.c), Linux x86_64 numbers and
 * semantics. Registered in the table of kernel/arch/x86_64/syscall.c
 */
uint64_t sys_socket(uint64_t domain, uint64_t type, uint64_t proto);                    // 41
uint64_t sys_connect(uint64_t fd, uint64_t addr, uint64_t len);                         // 42
uint64_t sys_accept(uint64_t fd, uint64_t addr, uint64_t lenp);                         // 43
uint64_t sys_sendto(uint64_t fd, uint64_t buf, uint64_t len, uint64_t flags, uint64_t addr,
                    uint64_t alen);                                                     // 44
uint64_t sys_recvfrom(uint64_t fd, uint64_t buf, uint64_t len, uint64_t flags, uint64_t addr,
                      uint64_t alen);                                                   // 45
uint64_t sys_sendmsg(uint64_t fd, uint64_t umsg, uint64_t flags);                       // 46
uint64_t sys_recvmsg(uint64_t fd, uint64_t umsg, uint64_t flags);                       // 47
uint64_t sys_shutdown(uint64_t fd, uint64_t how);                                       // 48
uint64_t sys_bind(uint64_t fd, uint64_t addr, uint64_t len);                            // 49
uint64_t sys_listen(uint64_t fd, uint64_t backlog);                                     // 50
uint64_t sys_getsockname(uint64_t fd, uint64_t addr, uint64_t lenp);                    // 51
uint64_t sys_getpeername(uint64_t fd, uint64_t addr, uint64_t lenp);                    // 52
uint64_t sys_socketpair(uint64_t domain, uint64_t type, uint64_t proto, uint64_t sv);   // 53
uint64_t sys_setsockopt(uint64_t fd, uint64_t level, uint64_t name, uint64_t val, uint64_t len);   // 54
uint64_t sys_getsockopt(uint64_t fd, uint64_t level, uint64_t name, uint64_t val, uint64_t lenp);  // 55

#endif
