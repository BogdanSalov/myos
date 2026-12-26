#ifndef LIBSYS_TYPES_H
#define LIBSYS_TYPES_H

#include <stdint.h>

/*
 * libsys: types and constants of MyOS's kernel objects (handles, rights,
 * signals). The integer types come from <stdint.h> of whatever C library
 * the program uses (MyOS's own, musl); libsys itself needs none.
 *
 * The values are the kernel's ABI (kernel/include/shared/handle.h in the source tree;
 * lib/libsys/abi-check.c checks at build time that both agree).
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
 * Signals: every object's 32-bit state, waited on with mx_object_wait_*.
 * Bits 0-4 mean the same for every type that has them, 24-31 are free for
 * programs (mx_object_signal on any object with MX_RIGHT_SIGNAL)
 */
#define MX_SIGNAL_NONE          0u
#define MX_SIGNAL_READABLE      (1u << 0)   // channel: a message waits; fd: POLLIN
#define MX_SIGNAL_WRITABLE      (1u << 1)   // channel: the peer's queue has room; fd: POLLOUT
#define MX_SIGNAL_PEER_CLOSED   (1u << 2)   // channel: the other end is gone; fd: POLLHUP
#define MX_SIGNAL_ERROR         (1u << 3)   // fd: POLLERR
#define MX_SIGNAL_SIGNALED      (1u << 4)   // event set, timer fired
#define MX_SIGNAL_READ_ENDED    (1u << 5)   // fd: POLLRDHUP, the peer sends nothing more
#define MX_SIGNAL_TERMINATED    MX_SIGNAL_SIGNALED  // process / thread ended
// Not a state: in the pending signals of a wait that ended with
// MX_ERR_CANCELED because another thread closed, moved or replaced the handle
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
#define MX_OBJ_TYPE_COUNT       16u // one past the last public kernel object type

// mx_object_get_info
typedef struct mx_object_info {
    mx_obj_type_t type;
    mx_rights_t rights;         // of this handle
    mx_koid_t koid;
    mx_signals_t signals;       // now
    uint32_t handle_count;   // handles to the object, in every process
} mx_object_info_t;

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
typedef struct mx_surface_info {
    uint32_t width;
    uint32_t height;
    uint32_t stride;            // bytes per row
    uint32_t format;            // MX_SURFACE_FORMAT_*
    mx_koid_t vmo_koid;
    uint64_t size;              // stride * height
} mx_surface_info_t;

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
#define MX_PRIV_ALL         0x7Fu
#define MX_PATH_READ        1u          // open to read, list, run
#define MX_PATH_WRITE       2u          // open to write; make, remove, rename
#define MX_PATH_LIST        4u          // list directories, stat; files stay closed (READ includes it)
#define MX_SUBJECT_MAX_RULES 32u
#define MX_SUBJECT_NAME_MAX 32u
#define MX_SUBJECT_SET_IDENTITY 1u
#define MX_TASK_EXITED      1u          // info flags: it has ended
#define MX_TASK_NEW         2u          // it hasn't started (mx_process_create, mx_thread_create)

typedef struct mx_process_info {
    int32_t pid;
    uint32_t flags;      // MX_TASK_*
    int32_t status;      // once exited: MX_WAIT_* below decode it
    uint32_t reserved;
} mx_process_info_t;

typedef struct mx_thread_info {
    int32_t tid;
    int32_t pid;         // its process
    uint32_t flags;      // MX_TASK_*
    uint32_t reserved;
} mx_thread_info_t;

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

/*
 * Inspection (mx_process_list_handles, mx_object_*): what the kernel shows
 * of its objects. A snapshot: it may have changed by the time it is read
 */
typedef struct mx_handle_record {
    mx_handle_t handle;         // its value in that process
    mx_obj_type_t type;
    mx_koid_t koid;
    mx_rights_t rights;
    mx_signals_t signals;       // now
    uint32_t handle_count;      // handles to the object, in every process
    uint32_t reserved;
    mx_koid_t peer_koid;        // channel: the other end while it has handles; else 0
    char info[48];              // the type's details: "queued=2" (channel), "size=4096 pages=1/1"
                                // (VMO), "armed next=10ms period=0ms fired=0" (timer), "pid=12
                                // exit=0" (process), "tid=13 pid=12" (thread), "file=tmpfs:3 rw" (fd)
} mx_handle_record_t;

// One live kernel object (with or without handles: in flight in a channel
// message, or only held by the kernel)
typedef struct mx_object_record {
    mx_koid_t koid;
    mx_obj_type_t type;
    mx_signals_t signals;       // the stored state (an fd object's poll state is not in it)
    uint32_t ref_count;         // kernel references (each handle holds one)
    uint32_t handle_count;
    mx_koid_t peer_koid;        // as in mx_handle_record_t
    char info[48];
} mx_object_record_t;

typedef struct mx_object_stats {
    uint32_t live[MX_OBJ_TYPE_COUNT];       // by type: objects alive now
    uint64_t created[MX_OBJ_TYPE_COUNT];    // since boot
    uint32_t total;                         // all alive
    uint32_t reserved;
} mx_object_stats_t;

// One thread of a process (mx_process_list_threads)
#define MX_THREAD_RUNNING   0u          // on a CPU now
#define MX_THREAD_READY     1u          // waits for a CPU
#define MX_THREAD_SLEEPING  2u          // blocked (wait says on what)
#define MX_THREAD_EXITED    3u          // ended, not freed yet

typedef struct mx_thread_record {
    int32_t tid;
    uint32_t state;             // MX_THREAD_*
    int32_t cpu;                // the CPU running it, else the one it ran on last
    int32_t timeout_ms;         // sleeping with a timeout: what is left, else -1
    char wait[16];              // sleeping: what for ("futex", "pipe", "handles", "socket",
                                // "tty", "sleep"..., "wait" when unnamed); else "-"
    uint64_t cpu_ms, user_ms, sys_ms;   // CPU time: all, in the program, in the kernel
    uint64_t voluntary_switches;        // gave the CPU away to sleep
    uint64_t involuntary_switches;      // preempted while ready
    uint64_t start_ms;          // uptime when it was made
    uint64_t stack_kb;          // user stack mapped now
    uint64_t sig_pending, sig_blocked;  // bit sig - 1
    uint64_t affinity;          // CPUs 0-63 it may run on
    uint64_t tls;               // its thread pointer (fs base)
} mx_thread_record_t;

typedef struct mx_process_entry {
    int32_t pid;
    char name[32];
} mx_process_entry_t;

// An exit status (waitpid form): exited with a code, or ended by a signal
#define MX_WAIT_EXITED(s)       (((s) & 0x7f) == 0)
#define MX_WAIT_EXIT_CODE(s)    (((s) >> 8) & 0xff)
#define MX_WAIT_SIGNALED(s)     (((s) & 0x7f) != 0 && ((s) & 0x7f) != 0x7f)
#define MX_WAIT_TERM_SIGNAL(s)  ((s) & 0x7f)

#endif
