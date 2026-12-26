/*
 * libsys: build-time check that its copy of the kernel ABI (lib/libsys/include,
 * lib/libsys/src/sys.h) agrees with the kernel's headers. Compiled with the
 * in-tree programs' flags; makes no code
 */

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <syscall_nr.h>
#include <handle.h>
#include <device.h>
#include <input.h>
#include <net/netctl.h>
#include "src/sys.h"

#define SAME(a, b) _Static_assert((long long) (a) == (long long) (b), #a " != " #b)
#define SAME_SIZE(a, b) _Static_assert(sizeof(a) == sizeof(b), "sizeof " #a " != " #b)
#define SAME_FIELD(a, fa, b, fb) _Static_assert(__builtin_offsetof(a, fa) == __builtin_offsetof(b, fb), \
                                                #a "." #fa " moved")

SAME(MX_ERR_NOT_PERMITTED, -EPERM);
SAME(MX_ERR_NOT_FOUND, -ENOENT);
SAME(MX_ERR_INTERRUPTED, -EINTR);
SAME(MX_ERR_IO, -EIO);
SAME(MX_ERR_BAD_HANDLE, -EBADF);
SAME(MX_ERR_SHOULD_WAIT, -EAGAIN);
SAME(MX_ERR_NO_MEMORY, -ENOMEM);
SAME(MX_ERR_ACCESS_DENIED, -EACCES);
SAME(MX_ERR_BAD_ADDRESS, -EFAULT);
SAME(MX_ERR_BUSY, -EBUSY);
SAME(MX_ERR_ALREADY_EXISTS, -EEXIST);
SAME(MX_ERR_NO_DEVICE, -ENODEV);
SAME(MX_ERR_INVALID_ARGS, -EINVAL);
SAME(MX_ERR_NO_RESOURCES, -EMFILE);
SAME(MX_ERR_OUT_OF_RANGE, -EFBIG);
SAME(MX_ERR_PEER_CLOSED, -EPIPE);
SAME(MX_ERR_NOT_SUPPORTED, -ENOSYS);
SAME(MX_ERR_BUFFER_TOO_SMALL, -EMSGSIZE);
SAME(MX_ERR_BAD_STATE, -EBADFD);
SAME(MX_ERR_TIMED_OUT, -ETIMEDOUT);
SAME(MX_ERR_CANCELED, -ECANCELED);

SAME(MX_HANDLE_INVALID, H_INVALID);
SAME(MX_RIGHT_READ, H_RIGHT_READ);
SAME(MX_RIGHT_WRITE, H_RIGHT_WRITE);
SAME(MX_RIGHT_MAP, H_RIGHT_MAP);
SAME(MX_RIGHT_DUPLICATE, H_RIGHT_DUPLICATE);
SAME(MX_RIGHT_TRANSFER, H_RIGHT_TRANSFER);
SAME(MX_RIGHT_WAIT, H_RIGHT_WAIT);
SAME(MX_RIGHT_SIGNAL, H_RIGHT_SIGNAL);
SAME(MX_RIGHT_DESTROY, H_RIGHT_DESTROY);
SAME(MX_RIGHTS_ALL, H_RIGHTS_ALL);
SAME(MX_RIGHT_SAME_RIGHTS, H_RIGHT_SAME_RIGHTS);
SAME(MX_RIGHTS_EVENT, H_RIGHTS_EVENT);
SAME(MX_RIGHTS_TIMER, H_RIGHTS_TIMER);
SAME(MX_RIGHTS_CHANNEL, H_RIGHTS_CHANNEL);
SAME(MX_RIGHTS_VMO, H_RIGHTS_VMO);
SAME(MX_RIGHTS_PROCESS, H_RIGHTS_PROCESS);
SAME(MX_RIGHTS_THREAD, H_RIGHTS_THREAD);
SAME(MX_RIGHTS_FD, H_RIGHTS_FD);

SAME(MX_SIGNAL_READABLE, H_SIGNAL_READABLE);
SAME(MX_SIGNAL_WRITABLE, H_SIGNAL_WRITABLE);
SAME(MX_SIGNAL_PEER_CLOSED, H_SIGNAL_PEER_CLOSED);
SAME(MX_SIGNAL_ERROR, H_SIGNAL_ERROR);
SAME(MX_SIGNAL_SIGNALED, H_SIGNAL_SIGNALED);
SAME(MX_SIGNAL_TERMINATED, H_SIGNAL_TERMINATED);
SAME(MX_SIGNAL_HANDLE_CLOSED, H_SIGNAL_HANDLE_CLOSED);
SAME(MX_SIGNAL_USER0, H_SIGNAL_USER0);
SAME(MX_SIGNAL_USER_ALL, H_SIGNAL_USER_ALL);

SAME(MX_OBJ_TYPE_NONE, H_TYPE_NONE);
SAME(MX_OBJ_TYPE_EVENT, H_TYPE_EVENT);
SAME(MX_OBJ_TYPE_TIMER, H_TYPE_TIMER);
SAME(MX_OBJ_TYPE_CHANNEL, H_TYPE_CHANNEL);
SAME(MX_OBJ_TYPE_VMO, H_TYPE_VMO);
SAME(MX_OBJ_TYPE_FD, H_TYPE_FD);
SAME(MX_OBJ_TYPE_PROCESS, H_TYPE_PROCESS);
SAME(MX_OBJ_TYPE_THREAD, H_TYPE_THREAD);
SAME(MX_OBJ_TYPE_SURFACE, H_TYPE_SURFACE);
SAME(MX_RIGHTS_SURFACE, H_RIGHTS_SURFACE);
SAME(MX_SURFACE_FORMAT_XRGB8888, H_SURFACE_FORMAT_XRGB8888);
SAME_SIZE(mx_surface_info_t, h_surface_info_t);
SAME_FIELD(mx_surface_info_t, stride, h_surface_info_t, stride);
SAME_FIELD(mx_surface_info_t, vmo_koid, h_surface_info_t, vmo_koid);
SAME_FIELD(mx_surface_info_t, size, h_surface_info_t, size);
SAME(MX_OBJ_TYPE_SUBJECT, H_TYPE_SUBJECT);
SAME(MX_OBJ_TYPE_DEVICE, H_TYPE_DEVICE);
SAME(MX_OBJ_TYPE_INTERRUPT, H_TYPE_INTERRUPT);
SAME(MX_OBJ_TYPE_DMA, H_TYPE_DMA);
SAME(MX_OBJ_TYPE_ASPACE, H_TYPE_ASPACE);
SAME(MX_OBJ_TYPE_COUNT, H_TYPE_ASPACE + 1);
SAME(MX_RIGHTS_SUBJECT, H_RIGHTS_SUBJECT);
SAME(MX_PRIV_MOUNT, H_SUBJECT_PRIV_MOUNT);
SAME(MX_PRIV_POWER, H_SUBJECT_PRIV_POWER);
SAME(MX_PRIV_INPUT, H_SUBJECT_PRIV_INPUT);
SAME(MX_PRIV_NET, H_SUBJECT_PRIV_NET);
SAME(MX_PRIV_CONSOLE, H_SUBJECT_PRIV_CONSOLE);
SAME(MX_PRIV_IDENTITY, H_SUBJECT_PRIV_IDENTITY);
SAME(MX_PRIV_DEVICE, H_SUBJECT_PRIV_DEVICE);
SAME(MX_PRIV_ALL, H_SUBJECT_PRIV_ALL);
SAME(MX_PATH_READ, H_SUBJECT_PATH_READ);
SAME(MX_PATH_WRITE, H_SUBJECT_PATH_WRITE);
SAME(MX_PATH_LIST, H_SUBJECT_PATH_LIST);
SAME(MX_SUBJECT_MAX_RULES, H_SUBJECT_MAX_RULES);
SAME(MX_SUBJECT_NAME_MAX, H_SUBJECT_NAME_MAX);
SAME(MX_SUBJECT_SET_IDENTITY, H_SUBJECT_SET_IDENTITY);
SAME_SIZE(mx_subject_rule_t, h_subject_rule_t);
SAME_FIELD(mx_subject_rule_t, rights, h_subject_rule_t, rights);
SAME_SIZE(mx_subject_args_t, h_subject_args_t);
SAME_FIELD(mx_subject_args_t, parent, h_subject_args_t, parent);
SAME_FIELD(mx_subject_args_t, privs, h_subject_args_t, privs);
SAME_FIELD(mx_subject_args_t, badge, h_subject_args_t, badge);
SAME_FIELD(mx_subject_args_t, rules, h_subject_args_t, rules);
SAME_FIELD(mx_subject_args_t, num_rules, h_subject_args_t, nrules);
SAME_FIELD(mx_subject_args_t, name, h_subject_args_t, name);
SAME_SIZE(mx_subject_info_t, h_subject_info_t);
SAME_FIELD(mx_subject_info_t, parent_koid, h_subject_info_t, parent_koid);
SAME_FIELD(mx_subject_info_t, badge, h_subject_info_t, badge);
SAME_FIELD(mx_subject_info_t, privs, h_subject_info_t, privs);
SAME_FIELD(mx_subject_info_t, num_rules, h_subject_info_t, nrules);
SAME_FIELD(mx_subject_info_t, name, h_subject_info_t, name);

SAME(MX_TIME_INFINITE, H_TIMEOUT_INFINITE);
SAME(MX_WAIT_MANY_MAX, H_WAIT_MANY_MAX);
SAME(MX_TIMER_RELATIVE, H_TIMER_RELATIVE);
SAME(MX_TIMER_MIN_PERIOD, H_TIMER_MIN_PERIOD);
SAME(MX_CHANNEL_MAX_BYTES, H_CHANNEL_MAX_BYTES);
SAME(MX_CHANNEL_MAX_HANDLES, H_CHANNEL_MAX_HANDLES);
SAME(MX_CHANNEL_MAX_QUEUE, H_CHANNEL_MAX_QUEUE);
SAME(MX_VMO_MAX_SIZE, H_VMO_MAX_SIZE);
SAME(MX_VMO_CHILD_SNAPSHOT, H_VMO_CHILD_SNAPSHOT);
SAME(MX_VM_PERM_READ, PROT_READ);
SAME(MX_VM_PERM_WRITE, PROT_WRITE);
SAME(MX_VM_PERM_EXECUTE, PROT_EXEC);
SAME(MX_VM_SPECIFIC, MAP_FIXED);
SAME(MX_FD_CLOEXEC, O_CLOEXEC);
SAME(MX_SPAWN_NEW_PGROUP, H_SPAWN_NEW_PGROUP);
SAME(MX_SPAWN_NEW_SESSION, H_SPAWN_NEW_SESSION);
SAME(MX_SPAWN_MAX_HANDLES, H_SPAWN_MAX_HANDLES);
SAME(MX_TASK_EXITED, H_TASK_EXITED);
SAME(MX_TASK_NEW, H_TASK_NEW);
SAME(MX_RIGHTS_ASPACE, H_RIGHTS_ASPACE);
SAME(MX_ASPACE_MIN, H_ASPACE_MIN);
SAME(MX_PROCESS_NAME_MAX, H_PROCESS_NAME_MAX);
SAME(MX_START_MAX_FDS, H_START_MAX_FDS);

SAME_SIZE(mx_object_info_t, h_info_t);
SAME_FIELD(mx_object_info_t, type, h_info_t, type);
SAME_FIELD(mx_object_info_t, rights, h_info_t, rights);
SAME_FIELD(mx_object_info_t, koid, h_info_t, koid);
SAME_FIELD(mx_object_info_t, signals, h_info_t, signals);
SAME_FIELD(mx_object_info_t, handle_count, h_info_t, handles);
SAME_SIZE(mx_wait_item_t, h_wait_item_t);
SAME_FIELD(mx_wait_item_t, handle, h_wait_item_t, handle);
SAME_FIELD(mx_wait_item_t, waitfor, h_wait_item_t, waitfor);
SAME_FIELD(mx_wait_item_t, pending, h_wait_item_t, pending);
SAME_FIELD(mx_wait_item_t, flags, h_wait_item_t, flags);
SAME(MX_WAIT_CLEAR, H_WAIT_CLEAR);
SAME_SIZE(mx_process_info_t, h_process_info_t);
SAME_FIELD(mx_process_info_t, pid, h_process_info_t, pid);
SAME_FIELD(mx_process_info_t, flags, h_process_info_t, flags);
SAME_FIELD(mx_process_info_t, status, h_process_info_t, status);
SAME_SIZE(mx_thread_info_t, h_thread_info_t);
SAME_FIELD(mx_thread_info_t, tid, h_thread_info_t, tid);
SAME_FIELD(mx_thread_info_t, pid, h_thread_info_t, pid);
SAME_FIELD(mx_thread_info_t, flags, h_thread_info_t, flags);
SAME_SIZE(mx_sys_channel_read_args_t, h_channel_read_args_t);
SAME_FIELD(mx_sys_channel_read_args_t, nbytes, h_channel_read_args_t, nbytes);
SAME_FIELD(mx_sys_channel_read_args_t, actual_bytes, h_channel_read_args_t, actual_bytes);
SAME_FIELD(mx_sys_channel_read_args_t, actual_handles, h_channel_read_args_t, actual_handles);
SAME_SIZE(mx_thread_regs_t, h_thread_regs_t);
SAME_FIELD(mx_thread_regs_t, fs_base, h_thread_regs_t, fs_base);
SAME_FIELD(mx_thread_regs_t, rdi, h_thread_regs_t, rdi);
SAME_FIELD(mx_thread_regs_t, r8, h_thread_regs_t, r8);
SAME_SIZE(mx_sys_process_create_args_t, h_process_create_args_t);
SAME_FIELD(mx_sys_process_create_args_t, subject, h_process_create_args_t, subject);
SAME_FIELD(mx_sys_process_create_args_t, name, h_process_create_args_t, name);
SAME_SIZE(mx_sys_process_start_args_t, h_process_start_args_t);
SAME_FIELD(mx_sys_process_start_args_t, handles, h_process_start_args_t, handles);
SAME_FIELD(mx_sys_process_start_args_t, fds, h_process_start_args_t, fds);
SAME_FIELD(mx_sys_process_start_args_t, num_handles, h_process_start_args_t, nhandles);
SAME_FIELD(mx_sys_process_start_args_t, num_fds, h_process_start_args_t, nfds);
SAME_FIELD(mx_sys_process_start_args_t, regs, h_process_start_args_t, regs);

SAME(MX_SYS_READ, SYS_READ);
SAME(MX_SYS_OPEN, SYS_OPEN);
SAME(MX_SYS_CLOSE, SYS_CLOSE);
SAME(MX_SYS_GETDENTS64, SYS_GETDENTS64);
SAME(MX_SYS_NANOSLEEP, SYS_NANOSLEEP);
SAME(MX_SYS_GETCWD, SYS_GETCWD);
SAME(MX_SYS_CHDIR, SYS_CHDIR);
SAME(MX_SYS_CLOCK_GETTIME, SYS_CLOCK_GETTIME);
SAME(MX_SYS_H_CLOSE, SYS_H_CLOSE);
SAME(MX_SYS_H_DUPLICATE, SYS_H_DUPLICATE);
SAME(MX_SYS_H_REPLACE, SYS_H_REPLACE);
SAME(MX_SYS_H_WAIT_ONE, SYS_H_WAIT_ONE);
SAME(MX_SYS_H_WAIT_MANY, SYS_H_WAIT_MANY);
SAME(MX_SYS_H_SIGNAL, SYS_H_SIGNAL);
SAME(MX_SYS_H_INFO, SYS_H_INFO);
SAME(MX_SYS_EVENT_CREATE, SYS_EVENT_CREATE);
SAME(MX_SYS_TIMER_CREATE, SYS_TIMER_CREATE);
SAME(MX_SYS_TIMER_SET, SYS_TIMER_SET);
SAME(MX_SYS_TIMER_CANCEL, SYS_TIMER_CANCEL);
SAME(MX_SYS_TIMER_ACK, SYS_TIMER_ACK);
SAME(MX_SYS_CHANNEL_CREATE, SYS_CHANNEL_CREATE);
SAME(MX_SYS_CHANNEL_WRITE, SYS_CHANNEL_WRITE);
SAME(MX_SYS_CHANNEL_READ, SYS_CHANNEL_READ);
SAME(MX_SYS_VMO_CREATE, SYS_VMO_CREATE);
SAME(MX_SYS_VMO_READ, SYS_VMO_READ);
SAME(MX_SYS_VMO_WRITE, SYS_VMO_WRITE);
SAME(MX_SYS_VMO_GET_SIZE, SYS_VMO_GET_SIZE);
SAME(MX_SYS_VMO_MAP, SYS_VMO_MAP);
SAME(MX_SYS_VMO_CREATE_CHILD, SYS_VMO_CREATE_CHILD);
SAME(MX_SYS_H_FROM_FD, SYS_H_FROM_FD);
SAME(MX_SYS_FD_FROM_H, SYS_FD_FROM_H);
SAME(MX_SYS_PROCESS_SELF, SYS_PROCESS_SELF);
SAME(MX_SYS_THREAD_SELF, SYS_THREAD_SELF);
SAME(MX_SYS_PROCESS_SPAWN, SYS_PROCESS_SPAWN);
SAME(MX_SYS_PROCESS_KILL, SYS_PROCESS_KILL);
SAME(MX_SYS_PROCESS_INFO, SYS_PROCESS_INFO);
SAME(MX_SYS_THREAD_INFO, SYS_THREAD_INFO);
SAME(MX_SYS_STARTUP_HANDLES, SYS_STARTUP_HANDLES);
SAME(MX_SYS_PROCESS_SPAWN_CWD, SYS_PROCESS_SPAWN_CWD);
SAME(MX_SYS_INPUT_CONNECT, SYS_INPUT_CONNECT);
SAME(MX_SYS_CPRNG_DRAW, SYS_CPRNG_DRAW);
SAME(MX_SYS_CPRNG_ADD_ENTROPY, SYS_CPRNG_ADD_ENTROPY);
SAME(MX_CPRNG_ADD_ENTROPY_MAX, 256);
SAME(MX_INPUT_KEYBOARD, INPUT_DEV_KEYBOARD);
SAME(MX_INPUT_MOUSE, INPUT_DEV_MOUSE);
SAME(MX_SYS_NET_CONNECT, SYS_NET_CONNECT);
SAME(MX_SYS_SUBJECT_SELF, SYS_SUBJECT_SELF);
SAME(MX_SYS_SUBJECT_CREATE, SYS_SUBJECT_CREATE);
SAME(MX_SYS_SUBJECT_INFO, SYS_SUBJECT_INFO);
SAME(MX_SYS_PROCESS_CREATE, SYS_PROCESS_CREATE);
SAME(MX_SYS_ASPACE_MAP, SYS_ASPACE_MAP);
SAME(MX_SYS_ASPACE_UNMAP, SYS_ASPACE_UNMAP);
SAME(MX_SYS_ASPACE_PROTECT, SYS_ASPACE_PROTECT);
SAME(MX_SYS_THREAD_CREATE, SYS_THREAD_CREATE);
SAME(MX_SYS_THREAD_START, SYS_THREAD_START);
SAME(MX_SYS_PROCESS_START, SYS_PROCESS_START);
SAME(MX_NET_CONTROL, NETCTL_CONNECT_CONTROL);
SAME(MX_NET_EVENTS, NETCTL_CONNECT_EVENTS);

// Devices (libsys/device.h)
SAME(MX_SYS_H_SIGNAL_WAIT, SYS_H_SIGNAL_WAIT);
SAME(MX_SYS_DEVICE_ENUM, SYS_DEVICE_ENUM);
SAME(MX_SYS_DEVICE_OPEN, SYS_DEVICE_OPEN);
SAME(MX_SYS_DEVICE_INFO, SYS_DEVICE_INFO);
SAME(MX_SYS_DEVICE_GET_MMIO, SYS_DEVICE_GET_MMIO);
SAME(MX_SYS_DEVICE_IO_READ, SYS_DEVICE_IO_READ);
SAME(MX_SYS_DEVICE_IO_WRITE, SYS_DEVICE_IO_WRITE);
SAME(MX_SYS_DEVICE_SET_DMA, SYS_DEVICE_SET_DMA);
SAME(MX_SYS_DEVICE_RESET, SYS_DEVICE_RESET);
SAME(MX_SYS_DEVICE_GET_INTERRUPT, SYS_DEVICE_GET_INTERRUPT);
SAME(MX_SYS_INTERRUPT_SET_CPU, SYS_INTERRUPT_SET_CPU);
SAME(MX_SYS_VMO_CREATE_CONTIGUOUS, SYS_VMO_CREATE_CONTIGUOUS);
SAME(MX_SYS_DMA_PIN, SYS_DMA_PIN);
SAME(MX_SYS_DMA_UNPIN, SYS_DMA_UNPIN);
SAME(MX_SYS_PCI_CONFIG_READ, SYS_PCI_CONFIG_READ);
SAME(MX_SYS_PCI_CONFIG_WRITE, SYS_PCI_CONFIG_WRITE);
SAME(MX_RIGHTS_DEVICE, H_RIGHTS_DEVICE);
SAME(MX_RIGHTS_INTERRUPT, H_RIGHTS_INTERRUPT);
SAME(MX_RIGHTS_DMA, H_RIGHTS_DMA);
SAME(MX_RESOURCE_NONE, H_RESOURCE_NONE);
SAME(MX_RESOURCE_MMIO, H_RESOURCE_MMIO);
SAME(MX_RESOURCE_IO, H_RESOURCE_IO);
SAME(MX_RESOURCE_PREFETCH, H_RESOURCE_PREFETCH);
SAME(MX_BUS_PCI, H_BUS_PCI);
SAME(MX_DEVICE_CAN_RESET, H_DEVICE_CAN_RESET);
SAME(MX_DEVICE_TAKEN, H_DEVICE_TAKEN);
SAME(MX_DEVICE_RESOURCES, H_DEVICE_RESOURCES);
SAME(MX_MMIO_WC, H_MMIO_WC);
SAME(MX_DMA_READ, H_DMA_READ);
SAME(MX_DMA_WRITE, H_DMA_WRITE);
SAME_SIZE(mx_resource_t, h_resource_t);
SAME_FIELD(mx_resource_t, size, h_resource_t, size);
SAME_FIELD(mx_resource_t, type, h_resource_t, type);
SAME_FIELD(mx_resource_t, flags, h_resource_t, flags);
SAME_SIZE(mx_pci_id_t, h_pci_id_t);
SAME_FIELD(mx_pci_id_t, class_code, h_pci_id_t, class_code);
SAME_FIELD(mx_pci_id_t, vendor, h_pci_id_t, vendor);
SAME_FIELD(mx_pci_id_t, subsys_id, h_pci_id_t, subsys_id);
SAME_FIELD(mx_pci_id_t, config_size, h_pci_id_t, config_size);
SAME_SIZE(mx_device_info_t, h_device_info_t);
SAME_FIELD(mx_device_info_t, flags, h_device_info_t, flags);
SAME_FIELD(mx_device_info_t, interrupts, h_device_info_t, interrupts);
SAME_FIELD(mx_device_info_t, name, h_device_info_t, name);
SAME_FIELD(mx_device_info_t, driver, h_device_info_t, driver);
SAME_FIELD(mx_device_info_t, resource, h_device_info_t, resource);
SAME_FIELD(mx_device_info_t, pci, h_device_info_t, pci);
SAME_SIZE(mx_dma_seg_t, h_dma_seg_t);
SAME_FIELD(mx_dma_seg_t, len, h_dma_seg_t, len);
SAME_SIZE(mx_sys_dma_pin_args_t, h_dma_pin_args_t);
SAME_FIELD(mx_sys_dma_pin_args_t, vmo, h_dma_pin_args_t, vmo);
SAME_FIELD(mx_sys_dma_pin_args_t, options, h_dma_pin_args_t, options);
SAME_FIELD(mx_sys_dma_pin_args_t, offset, h_dma_pin_args_t, offset);
SAME_FIELD(mx_sys_dma_pin_args_t, len, h_dma_pin_args_t, len);
SAME_FIELD(mx_sys_dma_pin_args_t, max_addr, h_dma_pin_args_t, max_addr);
SAME_FIELD(mx_sys_dma_pin_args_t, segs, h_dma_pin_args_t, segs);
SAME_FIELD(mx_sys_dma_pin_args_t, max_segs, h_dma_pin_args_t, max_segs);
SAME_FIELD(mx_sys_dma_pin_args_t, num_segs, h_dma_pin_args_t, num_segs);
