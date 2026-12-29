#ifndef LIBSYS_TYPES_H
#define LIBSYS_TYPES_H

#include <stdint.h>
#include <object_info.h>

/*
 * libsys: types and constants of MyOS's kernel objects (handles, rights,
 * signals). The integer types come from <stdint.h> of whatever C library
 * the program uses (MyOS's own, musl); libsys itself needs none.
 *
 * The values are the kernel's ABI (kernel/include/shared/handle.h in the source tree;
 * lib/libsys/abi-check.c checks at build time that both agree). What the kernel tells
 * about its objects (MX_INFO_*, mx_*_info_t, mx_*_record_t) is in object_info.h, the
 * kernel's own header.
 */

typedef int32_t  mx_handle_t;    // a handle: odd, >= 2049; MX_HANDLE_INVALID = none
typedef int32_t  mx_status_t;    // MX_OK or MX_ERR_* (libsys/status.h)
typedef uint32_t mx_rights_t;    // MX_RIGHT_* bits
typedef uint32_t mx_signals_t;   // MX_SIGNAL_* bits
typedef uint32_t mx_obj_type_t;  // MX_OBJ_TYPE_*
typedef uint64_t mx_koid_t;      // an object's id, the same through every handle
typedef int64_t  mx_time_t;      // a point of CLOCK_MONOTONIC, nanoseconds
typedef int64_t  mx_duration_t;  // a time span, nanoseconds

#define MX_HANDLE_INVALID   ((mx_handle_t) 0)

// Durations. Waits take a relative timeout: < 0 forever, 0 only checks
#define MX_TIME_INFINITE    ((mx_duration_t) -1)
#define MX_NSEC(n)          ((mx_duration_t) (n))
#define MX_USEC(n)          ((mx_duration_t) (n) * 1000LL)
#define MX_MSEC(n)          ((mx_duration_t) (n) * 1000000LL)
#define MX_SEC(n)           ((mx_duration_t) (n) * 1000000000LL)

/*
 * Rights of a handle. A duplicate can only have fewer; MX_RIGHT_SAME_RIGHTS
 * (duplicate / replace) keeps them
 */
#define MX_RIGHT_NONE       0u
#define MX_RIGHT_READ       (1u << 0)   // read data / state (channel read, VMO read, info)
#define MX_RIGHT_WRITE      (1u << 1)   // write data (channel write, VMO write, timer set)
#define MX_RIGHT_MAP        (1u << 2)   // map into memory (VMO)
#define MX_RIGHT_DUPLICATE  (1u << 3)   // mx_handle_duplicate
#define MX_RIGHT_TRANSFER   (1u << 4)   // send to another process (channel, spawn)
#define MX_RIGHT_WAIT       (1u << 5)   // mx_object_wait_*
#define MX_RIGHT_SIGNAL     (1u << 6)   // mx_object_signal
#define MX_RIGHT_DESTROY    (1u << 7)   // end the object (mx_process_kill)
#define MX_RIGHTS_ALL       0xFFu
#define MX_RIGHT_SAME_RIGHTS (1u << 31)

// The rights a new object's handle gets
#define MX_RIGHTS_EVENT     (MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER | MX_RIGHT_WAIT | MX_RIGHT_SIGNAL)
#define MX_RIGHTS_TIMER     (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER | \
                             MX_RIGHT_WAIT | MX_RIGHT_SIGNAL)
#define MX_RIGHTS_CHANNEL   (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_TRANSFER | MX_RIGHT_WAIT | \
                             MX_RIGHT_SIGNAL)
#define MX_RIGHTS_VMO       (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_MAP | MX_RIGHT_DUPLICATE | \
                             MX_RIGHT_TRANSFER | MX_RIGHT_WAIT | MX_RIGHT_SIGNAL)
#define MX_RIGHTS_PORT      (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER | \
                             MX_RIGHT_WAIT)
#define MX_RIGHTS_COUNTER   MX_RIGHTS_PORT
#define MX_RIGHTS_PROCESS   (MX_RIGHT_READ | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER | MX_RIGHT_WAIT | \
                             MX_RIGHT_DESTROY)
#define MX_RIGHTS_THREAD    (MX_RIGHT_READ | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER | MX_RIGHT_WAIT)
// mx_handle_from_fd: these, plus READ / WRITE as the file was opened
#define MX_RIGHTS_FD        (MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER | MX_RIGHT_WAIT)

/*
 * Signals: what every object tells about itself, 32 bits. States (bits 0-7, 24-31)
 * are true or not at the moment, waited on with mx_object_wait_* and ports: 0-4
 * mean the same for every type that has them, 24-31 are free for programs
 * (mx_object_signal on any object with MX_RIGHT_SIGNAL). News (bits 8-15) tell that
 * something happened: subscribe an event to them (mx_event_subscribe)
 */
#define MX_SIGNAL_NONE          0u
#define MX_SIGNAL_READABLE      (1u << 0)   // channel: a message waits; fd: POLLIN
#define MX_SIGNAL_WRITABLE      (1u << 1)   // channel: the peer's queue has room; fd: POLLOUT
#define MX_SIGNAL_PEER_CLOSED   (1u << 2)   // channel: the other end is gone; fd: POLLHUP
#define MX_SIGNAL_ERROR         (1u << 3)   // fd: POLLERR
#define MX_SIGNAL_SIGNALED      (1u << 4)   // event set, timer fired
#define MX_SIGNAL_READ_ENDED    (1u << 5)   // fd: POLLRDHUP, the peer sends nothing more
#define MX_SIGNAL_TERMINATED    MX_SIGNAL_SIGNALED  // process / thread ended
// News: CHANGED means the same for every type, 9-15 are per type
#define MX_SIGNAL_NEWS          0x0000FF00u
#define MX_SIGNAL_CHANGED       (1u << 8)   // fd: names in the directory, a file in it was written and
                                            // closed, or it went away; contents, size, time,
                                            // permissions of the file (not what mmap writes)
#define MX_SIGNAL_MOUNTS        (1u << 9)   // system: a disk came or went (MX_INFO_MOUNTS)
// Not a state: in the pending signals of a wait that ended with
// MX_ERR_CANCELED because another thread closed, moved or replaced the handle
#define MX_SIGNAL_POWER_CHANGED (1u << 10)
#define MX_SIGNAL_HANDLE_CLOSED (1u << 23)
#define MX_SIGNAL_USER0         (1u << 24)
#define MX_SIGNAL_USER(n)       (MX_SIGNAL_USER0 << (n))    // n 0-7
#define MX_SIGNAL_USER_ALL      0xFF000000u

// Object types (mx_object_get_info)
#define MX_OBJ_TYPE_NONE        0u
#define MX_OBJ_TYPE_EVENT       1u
#define MX_OBJ_TYPE_TIMER       2u
#define MX_OBJ_TYPE_CHANNEL     3u
#define MX_OBJ_TYPE_VMO         4u
#define MX_OBJ_TYPE_FD          5u  // an open file (mx_handle_from_fd)
#define MX_OBJ_TYPE_PROCESS     6u
#define MX_OBJ_TYPE_THREAD      7u
#define MX_OBJ_TYPE_SURFACE     8u
#define MX_OBJ_TYPE_SUBJECT     9u // on whose behalf processes run (mx_subject_*)
#define MX_OBJ_TYPE_DEVICE      10u // a hardware device for its driver (libsys/device.h)
#define MX_OBJ_TYPE_INTERRUPT   11u
#define MX_OBJ_TYPE_DMA         12u // memory pinned for a device
#define MX_OBJ_TYPE_PORT        13u // many objects in one wait (mx_port_*)
#define MX_OBJ_TYPE_COUNTER     14u
#define MX_OBJ_TYPE_ASPACE      15u // the memory of a process (mx_aspace_*)
#define MX_OBJ_TYPE_SYSTEM      16u // the machine and the kernel, to ask about (mx_system_open)

// mx_object_wait_many: one entry per handle; pending gets the signals on return
typedef struct mx_wait_item {
    mx_handle_t handle;
    mx_signals_t waitfor;       // satisfied when (signals & waitfor) != 0
    mx_signals_t pending;       // out
    uint32_t flags;             // MX_WAIT_CLEAR (only mx_object_signal_wait; else 0)
} mx_wait_item_t;
#define MX_WAIT_MANY_MAX    64u
// Clear the signals that end the wait (MX_RIGHT_SIGNAL; the ones mx_object_signal may change)
#define MX_WAIT_CLEAR       1u

// Timer: mx_timer_set options
#define MX_TIMER_RELATIVE   1u          // the deadline counts from now
#define MX_TIMER_MIN_PERIOD MX_USEC(100)

// Port: mx_port_bind options (0: reported by every wait as long as a signal is there)
#define MX_PORT_ONCE        1u          // once, then off until it is bound again
#define MX_PORT_EDGE        2u          // once each time the object announces a signal
#define MX_PORT_WAIT_MAX    64u         // packets one wait gives
#define MX_PORT_MAX_QUEUED  1024u       // packets of programs waiting in a port
#define MX_PORT_MAX_NESTING 5u          // ports bound to ports, in a row

#define MX_PORT_PACKET_SIGNAL   1u      // of a bound object
#define MX_PORT_PACKET_USER     2u      // of mx_port_queue

typedef struct mx_port_packet {
    uint64_t key;
    uint32_t type;              // MX_PORT_PACKET_*
    mx_signals_t signals;       // SIGNAL: which of the bound ones are set
    uint64_t data[2];           // USER
} mx_port_packet_t;

// Counter
#define MX_COUNTER_MAX      0xFFFFFFFFFFFFFFFEull
#define MX_COUNTER_ONE      1u          // mx_counter_take: 1, not all of it

// Channel limits
#define MX_CHANNEL_MAX_BYTES    65536u
#define MX_CHANNEL_MAX_HANDLES  64u
#define MX_CHANNEL_MAX_QUEUE    256u    // messages waiting at one end

// mx_channel_call: the request written and the buffers for the reply
typedef struct mx_channel_call_args {
    const void *wr_bytes;
    const mx_handle_t *wr_handles;
    uint32_t wr_num_bytes;
    uint32_t wr_num_handles;
    void *rd_bytes;
    mx_handle_t *rd_handles;
    uint32_t rd_num_bytes;
    uint32_t rd_num_handles;
} mx_channel_call_args_t;

// VMO
#define MX_VMO_MAX_SIZE     (256ULL << 20)
// mx_vmo_create_child options
#define MX_VMO_CHILD_SNAPSHOT 1u        // copy-on-write
// mx_vmo_map options: permissions (the same bits as PROT_*) and placement
#define MX_VM_PERM_READ     0x1u
#define MX_VM_PERM_WRITE    0x2u
#define MX_VM_PERM_EXECUTE  0x4u
#define MX_VM_SPECIFIC      0x10u       // exactly at addr (MAP_FIXED)

// Surface: a window buffer's layout over a VMO
#define MX_RIGHTS_SURFACE   (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_MAP | MX_RIGHT_DUPLICATE | \
                             MX_RIGHT_TRANSFER | MX_RIGHT_WAIT)
#define MX_SURFACE_FORMAT_XRGB8888 1u

// mx_handle_to_fd options
#define MX_FD_CLOEXEC       02000000u   // O_CLOEXEC

// Input devices of the kernel (mx_input_connect)
#define MX_INPUT_KEYBOARD   0u
#define MX_INPUT_MOUSE      1u

// Network control channels of the kernel (mx_net_connect)
#define MX_NET_CONTROL      0u          // requests and replies
#define MX_NET_EVENTS       1u          // state change events, read only

// Processes and threads
#define MX_SPAWN_NEW_PGROUP 0x1u        // the child leads a new process group
#define MX_SPAWN_NEW_SESSION 0x2u       // a new session; fd 0's terminal its controlling one
#define MX_SPAWN_MAX_HANDLES 64u

// Subjects (mx_subject_*)
#define MX_RIGHTS_SUBJECT   (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER)
#define MX_PRIV_MOUNT       (1u << 0)   // mount, umount
#define MX_PRIV_POWER       (1u << 1)   // power off, reboot
#define MX_PRIV_INPUT       (1u << 2)   // mx_input_connect
#define MX_PRIV_NET         (1u << 3)   // change the network configuration
#define MX_PRIV_CONSOLE     (1u << 4)   // take the output of /dev/console
#define MX_PRIV_IDENTITY    (1u << 5)   // subjects with another name and badge
#define MX_PRIV_DEVICE      (1u << 6)   // mx_pci_open: drive devices
#define MX_PRIV_INSPECT     (1u << 7)   // mx_system_open: look at the whole system
#define MX_PRIV_ALL         0xFFu
#define MX_PATH_READ        1u          // open to read, list, run
#define MX_PATH_WRITE       2u          // open to write; make, remove, rename
#define MX_PATH_LIST        4u          // list directories, stat; files stay closed (READ includes it)
#define MX_SUBJECT_MAX_RULES 32u
#define MX_SUBJECT_NAME_MAX 32u
#define MX_SUBJECT_SET_IDENTITY 1u
#define MX_TASK_EXITED      1u          // info flags: it has ended
#define MX_TASK_NEW         2u          // it hasn't started (mx_process_create, mx_thread_create)

// Processes made step by step (mx_process_create)
#define MX_RIGHTS_ASPACE    (MX_RIGHT_WRITE | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER)
#define MX_ASPACE_MIN       0x800000ULL // the lowest address of a program
#define MX_PROCESS_NAME_MAX 16u
#define MX_START_MAX_FDS    64u

// The registers a thread starts with. ip, sp and fs_base: addresses of its program;
// flags: the arithmetic ones and DF, the others are ignored
typedef struct mx_thread_regs {
    uint64_t rip, rsp, rflags, fs_base;
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
} mx_thread_regs_t;

// mx_process_start
typedef struct mx_process_start_args {
    const mx_handle_t *handles;     // they move to the process, like with mx_process_spawn
    uint32_t num_handles;           // <= MX_SPAWN_MAX_HANDLES
    uint32_t num_fds;               // <= MX_START_MAX_FDS
    const int32_t *fds;             // descriptors of the caller that become its 0, 1, 2... (-1: closed)
    mx_thread_regs_t regs;          // of its first thread
} mx_process_start_args_t;

// The system (mx_system_open)
#define MX_RIGHTS_SYSTEM    (MX_RIGHT_READ | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER | MX_RIGHT_WAIT)

// An exit status (waitpid form): exited with a code, or ended by a signal
#define MX_WAIT_EXITED(s)       (((s) & 0x7f) == 0)
#define MX_WAIT_EXIT_CODE(s)    (((s) >> 8) & 0xff)
#define MX_WAIT_SIGNALED(s)     (((s) & 0x7f) != 0 && ((s) & 0x7f) != 0x7f)
#define MX_WAIT_TERM_SIGNAL(s)  ((s) & 0x7f)

#endif
