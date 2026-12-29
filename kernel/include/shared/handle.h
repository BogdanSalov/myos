#ifndef LIB_HANDLE_H
#define LIB_HANDLE_H

#include <types.h>
#include "object_info.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Handles: capabilities to kernel objects (events, timers, channels, memory
 * objects, processes, threads), a system beside the POSIX file descriptors.
 * Shared by the kernel (kernel/proc/handle.c, kernel/include/proc/kobject.h) and
 * the programs (libsys; the h_* calls of lib/libmyos/handle.c).
 *
 * A handle is a positive int, always odd and >= 2049, so it is never mistaken
 * for a file descriptor; H_INVALID (0) is "no handle". It names one entry of
 * the process's handle table: the object and the rights this handle has. A
 * closed handle's value is not reused for a long time (a generation count), so
 * a stale handle gives EBADF instead of reaching another object.
 *
 * Handles are per process: fork gives the child an empty table, exec closes
 * them all (they move between processes only explicitly: channels, spawn).
 * Ending the process closes them.
 */

#define H_INVALID           0

// Rights of a handle: a duplicate can only have fewer
#define H_RIGHT_READ        (1u << 0)   // read data / state (channel read, VMO read)
#define H_RIGHT_WRITE       (1u << 1)   // write data (channel write, VMO write)
#define H_RIGHT_MAP         (1u << 2)   // mmap (VMO)
#define H_RIGHT_DUPLICATE   (1u << 3)   // h_duplicate
#define H_RIGHT_TRANSFER    (1u << 4)   // send to another process (channel write)
#define H_RIGHT_WAIT        (1u << 5)   // h_wait_one / h_wait_many
#define H_RIGHT_SIGNAL      (1u << 6)   // h_signal
#define H_RIGHT_DESTROY     (1u << 7)   // end the object (h_process_kill)
#define H_RIGHTS_ALL        0xFFu
#define H_RIGHT_SAME_RIGHTS (1u << 31)  // h_duplicate / h_replace: keep the rights

/*
 * Signals: what every object tells about itself, 32 bits. Two kinds:
 *   states  bits 0-7 and 24-31: true or not at the moment, waited on with h_wait_*
 *           and ports. 0-4 have the same meaning for every type that has them, 24-31
 *           are free for programs (h_signal on any object with SIGNAL)
 *   news    bits 8-15 (H_SIGNAL_NEWS): something happened, and nothing of it is left to
 *           look at. Only an event that subscribed gets them (below); a wait or a
 *           port refuses them (EINVAL), because it could miss them
 */
#define H_SIGNAL_READABLE       (1u << 0)
#define H_SIGNAL_WRITABLE       (1u << 1)
#define H_SIGNAL_PEER_CLOSED    (1u << 2)   // the other end is gone (hangup)
#define H_SIGNAL_ERROR          (1u << 3)
#define H_SIGNAL_SIGNALED       (1u << 4)   // event set, timer fired, process ended
#define H_SIGNAL_TERMINATED     H_SIGNAL_SIGNALED   // process / thread: it has ended
#define H_SIGNAL_READ_ENDED     (1u << 5)   // file (fd): the other side sends no more (POLLRDHUP)
// News: CHANGED means the same for every type, 9-15 are per type
#define H_SIGNAL_NEWS           0x0000FF00u
#define H_SIGNAL_CHANGED        (1u << 8)   // what is in it is different. A directory: its names, a
                                            // file in it was written and closed, or itself was
                                            // renamed, removed, unmounted; a file: contents, size,
                                            // time, permissions, not what is written through mmap.
                                            // Not in /proc and /dev
#define H_SIGNAL_MOUNTS         (1u << 9)   // system: MX_INFO_MOUNTS, a disk came or went
// Not a state: set in the pending signals of a wait that ended with ECANCELED
// because another thread closed (or moved, or replaced) that handle
#define H_SIGNAL_POWER_CHANGED (1u << 10)   // cached power supplies changed
#define H_SIGNAL_HANDLE_CLOSED  (1u << 23)
#define H_SIGNAL_USER0          (1u << 24)
#define H_SIGNAL_USER(n)        (H_SIGNAL_USER0 << (n))     // n 0-7
#define H_SIGNAL_USER_ALL       0xFF000000u

// Object types (MX_INFO_OBJECT)
#define H_TYPE_NONE         0
#define H_TYPE_EVENT        1
#define H_TYPE_TIMER        2
#define H_TYPE_CHANNEL      3
#define H_TYPE_VMO          4
#define H_TYPE_FD           5   // an open file: what a descriptor names
#define H_TYPE_PROCESS      6
#define H_TYPE_THREAD       7
#define H_TYPE_SURFACE      8
#define H_TYPE_SUBJECT      9  // on whose behalf processes run
#define H_TYPE_DEVICE       10  // a hardware device for its driver (shared/device.h)
#define H_TYPE_INTERRUPT    11
#define H_TYPE_DMA          12  // memory pinned for a device
#define H_TYPE_PORT         13  // what became ready of many objects
#define H_TYPE_COUNTER      14
#define H_TYPE_ASPACE       15  // the memory of a process
#define H_TYPE_SYSTEM       16  // the machine and the kernel, to ask about

// Default rights of a new event
#define H_RIGHTS_EVENT      (H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER | H_RIGHT_WAIT | H_RIGHT_SIGNAL)
// Rights of h_from_fd(fd, H_RIGHT_SAME_RIGHTS): these, plus READ / WRITE as
// the file was opened
#define H_RIGHTS_FD         (H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER | H_RIGHT_WAIT)

/*
 * Event (kernel/proc/event.c): an object that is only its signals. A program sets
 * and clears them (h_signal), or subscribes the event to other objects:
 *
 *   event_subscribe(event, h, signals, set)
 *
 * From then on, each time the object of h announces one of signals (states and
 * news alike; a state that is there already counts), the event gets set (SIGNALED,
 * USER bits), and keeps it until somebody clears it. So nothing is missed between two
 * waits, and what one subscriber clears the others still have. The way to
 * follow something:
 *
 *   subscribe; then in a loop: clear the event, look at the object, wait for the event
 *
 * One event can follow many objects, with different USER bits to know them by.
 * Several changes are one signal: it says "look", not how often or what. SIGNAL on
 * the event, WAIT on h. The subscription belongs to the handle h: subscribing it again
 * replaces the old one (another handle to the same object is another subscription),
 * event_unsubscribe, closing or moving h ends it; it keeps no object alive.
 * ENOSYS: this object doesn't have such news. ELOOP: h is a port, or an event with
 * subscriptions of its own (or the event is subscribed to): wait for it instead
 */

// h_wait_many: one entry per handle. pending gets the object's signals on return
typedef struct h_wait_item {
    int32_t handle;
    uint32_t waitfor;           // satisfied when (signals & waitfor) != 0
    uint32_t pending;           // out
    uint32_t flags;             // H_WAIT_* (h_signal_wait; h_wait_many ignores it)
} h_wait_item_t;

#define H_WAIT_MANY_MAX     64

/*
 * h_signal_wait(h, clear, set, items, count, timeout): h_signal (h H_INVALID:
 * none) and h_wait_many in one call, for a server that answers one client and
 * waits for the next one, or a client that asks and waits. A thread woken by
 * the signal runs on this CPU when the caller goes to sleep: a switch, no
 * interrupt to another CPU. With H_WAIT_CLEAR the signals of waitfor that
 * ended the wait are cleared (needs H_RIGHT_SIGNAL, and only those h_signal may
 * change): an interrupt or a doorbell event costs no second call
 */
#define H_WAIT_CLEAR        1u

#define H_TIMEOUT_INFINITE  (-1LL)

// Default rights of a new timer, channel end, memory object
#define H_RIGHTS_TIMER      (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER | \
                             H_RIGHT_WAIT | H_RIGHT_SIGNAL)
#define H_RIGHTS_CHANNEL    (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_TRANSFER | H_RIGHT_WAIT | H_RIGHT_SIGNAL)
#define H_RIGHTS_VMO        (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_MAP | H_RIGHT_DUPLICATE | \
                             H_RIGHT_TRANSFER | H_RIGHT_WAIT | H_RIGHT_SIGNAL)

/*
 * Timer (kernel/proc/ktimer.c): SIGNALED when it fires. Times are CLOCK_MONOTONIC
 * nanoseconds. h_timer_set arms it (again): at deadline (absolute, or from
 * now with H_TIMER_RELATIVE), then every period_ns if period_ns > 0.
 * h_timer_ack (READ) returns how many times it fired since the last ack (0:
 * not yet) and clears SIGNALED, like read() of a Linux timerfd. h_timer_cancel
 * disarms it and clears SIGNALED. set and cancel need WRITE
 */
#define H_TIMER_RELATIVE    1
#define H_TIMER_MIN_PERIOD  100000LL    // 100 us: shorter periods are refused (EINVAL)

/*
 * Counter (kernel/proc/counter.c): a 64-bit number, for telling another thread
 * or process how much there is to do. h_counter_add (WRITE) adds to it, EAGAIN
 * when it would pass H_COUNTER_MAX. h_counter_take (READ) gives its value and
 * makes it 0, or with H_COUNTER_ONE takes 1 of it; EAGAIN when it is 0.
 * Signals: READABLE (not 0), WRITABLE (there is room for 1, and no add was refused
 * since the last take)
 */
#define H_COUNTER_MAX       0xFFFFFFFFFFFFFFFEULL
#define H_COUNTER_ONE       1u

/*
 * Port (kernel/proc/port.c): one wait for any number of objects. h_port_bind (WRITE
 * on the port, WAIT on h) tells the port once which signals of h matter and a
 * key to know it by; h_port_wait (READ) gives packets with the key and those
 * signals of the objects that have them now. The cost of a wait depends on how
 * many objects changed, not on how many are bound. options:
 *   0             in every wait as long as a signal is there
 *   H_PORT_EDGE   once each time the object announces a signal, also again
 *                 (another message in a channel): do all the work it stands for
 *   H_PORT_ONCE   once; then it is off until h is bound again
 * Binding h again changes its key, signals and options. The binding belongs to
 * the handle: h_port_unbind, closing or moving h ends it, and a port keeps no
 * object alive. The signals are those of the moment of the wait: what came and
 * went before nobody hears of (bind an event that subscribed to it). h_port_queue (WRITE) sends a packet of
 * the program's own (key and data).
 *
 * h_port_wait: how many packets (at most H_PORT_WAIT_MAX), ETIMEDOUT, EINTR,
 * ECANCELED (the last handle of the port was closed). Several threads may wait: a
 * change wakes one. A port is READABLE when a wait would give something, so it
 * can be bound to another port: ELOOP for a circle or more than H_PORT_MAX_NESTING
 * in a row. h_port_queue: EAGAIN with H_PORT_MAX_QUEUED packets waiting
 */
#define H_PORT_ONCE         1u
#define H_PORT_EDGE         2u
#define H_PORT_WAIT_MAX     64
#define H_PORT_MAX_QUEUED   1024
#define H_PORT_MAX_NESTING  5

#define H_PORT_PACKET_SIGNAL    1u
#define H_PORT_PACKET_USER      2u

typedef struct h_port_packet {
    uint64_t key;
    uint32_t type;              // H_PORT_PACKET_*
    uint32_t signals;           // SIGNAL: which of the bound ones are set
    uint64_t data[2];           // USER
} h_port_packet_t;

#define H_RIGHTS_PORT       (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER | H_RIGHT_WAIT)
#define H_RIGHTS_COUNTER    (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER | H_RIGHT_WAIT)

/*
 * Channel (kernel/proc/channel.c): two ends; a message (bytes and handles) written
 * to one end is read, whole, from the other, in order. The handles move: they
 * leave the writer's table (each needs TRANSFER) and get new values in the
 * reader's. Neither end can be sent through its own channel, nor an end
 * that holds (in its queue, or through the ends there) the end it would be
 * queued at: nobody could read such a loop again (EINVAL). A failed write
 * leaves every handle with the writer.
 * Signals: READABLE (a message waits), WRITABLE (the peer's queue has room),
 * PEER_CLOSED (the other end's last handle was closed; messages already
 * queued can still be read). Errors: EAGAIN (read: no message; write: the
 * peer has H_CHANNEL_MAX_QUEUE messages), EPIPE (the peer is closed; read:
 * and nothing is left), EMSGSIZE (read: a buffer is too small, the message
 * stays and its sizes are returned), EMFILE (read: no room for its handles).
 */
#define H_CHANNEL_MAX_BYTES     65536
#define H_CHANNEL_MAX_HANDLES   64
#define H_CHANNEL_MAX_QUEUE     256

// h_channel_read arguments (the kernel call takes a pointer to this)
typedef struct h_channel_read_args {
    void *bytes;
    int32_t *handles;
    uint32_t nbytes, nhandles;          // buffer sizes
    uint32_t actual_bytes;              // out: the message's sizes (also with EMSGSIZE)
    uint32_t actual_handles;
} h_channel_read_args_t;

/*
 * Memory object, VMO (kernel/proc/vmo.c): zeroed memory of a fixed size (pages are
 * allocated when first used, also through a mapping: a program that touches one
 * when there is no memory gets SIGSEGV), read and written with h_vmo_read/h_vmo_write
 * (READ/WRITE) and mapped shared with h_vmo_map (MAP, and READ for PROT_READ,
 * WRITE for PROT_WRITE; a mapping made without WRITE can't be mprotect'ed to
 * writable). Every mapping, in any process, sees the same pages; a mapping
 * keeps them after the handles are closed; munmap removes one. fork shares
 * the mappings, not the handles.
 *
 * SYS_VMO_CREATE_CHILD (libsys mx_vmo_create_child) with H_VMO_CHILD_SNAPSHOT
 * makes a new object with what [off,
 * off + len) of h holds now (READ and DUPLICATE; off page aligned, len too
 * unless it ends at the end of the object). Neither sees what is written to the
 * other later. The pages are shared until one of them writes, so it costs little.
 * EBUSY: pages are pinned for a device; EINVAL: device or contiguous memory
 */
#define H_VMO_MAX_SIZE      (256ULL << 20)
#define H_VMO_CHILD_SNAPSHOT    1u

/*
 * Processes and threads (kernel/proc/task.c). A handle to a process or thread gets
 * TERMINATED when it ends; the exit status stays readable through the handle
 * (MX_INFO_PROCESS) after the process is gone.
 *
 * h_process_spawn starts the program path (argv and envp NULL-terminated;
 * argv NULL: only the path; envp NULL: the default environment PATH, HOME...)
 * without fork, and returns a handle to it. The child starts in the caller's
 * directory and process group, with the caller's descriptors 0, 1, 2 only,
 * and with exactly the handles listed: they move out of the caller's table
 * (each needs TRANSFER; on any error none moves) into the child's, where
 * h_startup_handles gives their values in the same order. flags: 0,
 * H_SPAWN_NEW_PGROUP (the child leads a new process group, like
 * setpgid(0, 0) before it runs; it stays in the caller's session) or
 * H_SPAWN_NEW_SESSION (it leads a new session, like setsid(), and the
 * terminal on descriptor 0 becomes its controlling terminal: ENOTTY when fd 0
 * is not a terminal, EPERM when that terminal belongs to another session).
 *
 * Its parent is the caller, so waitpid works as for any child (and SIGCHLD
 * comes). It also ends as a zombie no longer: once it has ended and no handle
 * to it is left, the kernel reaps it (waitpid then says ECHILD), so a program
 * that only uses the handle never leaves zombies.
 *
 * h_process_kill (DESTROY) ends a process like SIGKILL; 0 also when it has
 * ended already. h_process_self / h_thread_self: handles to the caller (a
 * process handle can kill it; for a process not started by h_process_spawn
 * the handle never reaps it: waitpid as usual).
 */
#define H_RIGHTS_PROCESS    (H_RIGHT_READ | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER | H_RIGHT_WAIT | \
                             H_RIGHT_DESTROY)
#define H_RIGHTS_THREAD     (H_RIGHT_READ | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER | H_RIGHT_WAIT)

/*
 * A process made step by step (kernel/proc/task.c), what h_process_spawn does in one:
 *
 *   process_create    an empty process that doesn't run: no memory, descriptors or
 *                     handles. Two handles: the process (H_RIGHTS_PROCESS + WRITE: to
 *                     start it and make threads in it) and its address space
 *   aspace_map...     its memory: VMOs mapped where the caller wants them, shared
 *                     with whoever has the VMO (a private copy: h_vmo_create_child first)
 *   process_start     its first thread runs, with the registers given
 *
 * Until it starts nobody sees it: it is in no list, has no parent and gets no
 * signals; its pid (MX_INFO_PROCESS, H_TASK_NEW) is taken already. The last handle
 * to it closed, or h_process_kill, and it is gone. From process_start on it is
 * a child of the caller like one from h_process_spawn: directory, session and
 * process group are the caller's, waitpid and SIGCHLD work, and the kernel
 * reaps it when no handle is left. It never has more rights than the caller of
 * process_create: the same subject, or one that caller has a handle to (WRITE).
 * It has no brk heap and no stack that grows by itself: only what is mapped.
 *
 * The address space (H_RIGHTS_ASPACE; WRITE for the three calls) stays the
 * process's while it runs, so its holder can change the memory later too. It ends
 * with the process, or when that runs exec: EBADFD then. aspace_map is
 * h_vmo_map into it: options PROT_* and MAP_FIXED, here anywhere from 8 MB
 * (H_ASPACE_MIN) to the end of the mmap area; without MAP_FIXED the kernel chooses.
 *
 * thread_create makes a thread that doesn't run in a process (WRITE; H_INVALID:
 * the caller's own), thread_start (WRITE) runs it. EBADFD: the process has not
 * started, has ended or runs exec, or the thread has started already.
 */
#define H_RIGHTS_ASPACE     (H_RIGHT_WRITE | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER)
#define H_ASPACE_MIN        0x800000ULL
#define H_PROCESS_NAME_MAX  16

typedef struct h_process_create_args {
    uint32_t size;              // sizeof(h_process_create_args_t)
    uint32_t flags;             // 0
    int32_t subject;            // H_INVALID: the caller's; else a subject with H_RIGHT_WRITE
    uint32_t reserved;
    char name[H_PROCESS_NAME_MAX];
} h_process_create_args_t;

// The registers a thread starts with. rip, rsp and fs_base are user addresses
// (else EINVAL); of rflags only the arithmetic flags and DF are used. The FPU, SSE and AVX
// registers are as in a new program
typedef struct h_thread_regs {
    uint64_t rip, rsp, rflags, fs_base;
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
} h_thread_regs_t;

typedef struct h_process_start_args {
    uint32_t size;              // sizeof(h_process_start_args_t)
    uint32_t flags;             // 0
    uint64_t handles;           // const int32_t *: they move to the process like with h_process_spawn
    uint64_t fds;               // const int32_t *: the caller's descriptors that become its 0, 1, 2...
    uint32_t nhandles;          // <= H_SPAWN_MAX_HANDLES
    uint32_t nfds;              // <= H_START_MAX_FDS; -1 in fds: that one stays closed
    h_thread_regs_t regs;
} h_process_start_args_t;
#define H_START_MAX_FDS     64

/* Surface (kernel/proc/surface.c): describes pixel storage backed by a VMO; the
 * compositor's clients hand their window buffers over as Surfaces. */
#define H_RIGHTS_SURFACE    (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_MAP | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER | H_RIGHT_WAIT)
#define H_SURFACE_FORMAT_XRGB8888 1u
#define H_SURFACE_MAX_WIDTH  8192u
#define H_SURFACE_MAX_HEIGHT 8192u

/*
 * Subject (kernel/proc/subject.c): on whose behalf a process runs. Every
 * process has one from its start to its end; children get the same unless the
 * spawn call names another (it needs a handle to it with WRITE). There are no
 * users in the kernel: a subject has
 *   - privileges, for the calls that act on the whole machine;
 *   - path rules: which files it can read and write. The longest rule that is
 *     a prefix of the path decides, a path without a rule is refused, no rules
 *     at all means no limit;
 *   - a name and a badge, 64 bits the kernel gives no meaning (authd puts the
 *     user there), so a service that holds a client's subject knows who it is;
 *   - a parent: the subject it was derived from.
 * A subject is derived from one the caller holds (parent H_INVALID: its own)
 * and never changes. Whatever it is given, it can do only what its parent can
 * too, so any program may run others with less than it has. Name and badge
 * are copied from the parent; H_SUBJECT_SET_IDENTITY gives new ones and needs
 * a parent with PRIV_IDENTITY. A process can signal and inspect the processes
 * of its own subject and of those derived from it.
 */
#define H_RIGHTS_SUBJECT    (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER)
#define H_SUBJECT_PRIV_MOUNT    (1u << 0)   // mount, umount
#define H_SUBJECT_PRIV_POWER    (1u << 1)   // power off, reboot
#define H_SUBJECT_PRIV_INPUT    (1u << 2)   // input_connect: the keyboard and mouse
#define H_SUBJECT_PRIV_NET      (1u << 3)   // network configuration
#define H_SUBJECT_PRIV_CONSOLE  (1u << 4)   // TIOCCONS
#define H_SUBJECT_PRIV_IDENTITY (1u << 5)   // derive subjects with another name and badge
#define H_SUBJECT_PRIV_DEVICE   (1u << 6)   // open devices to drive them (shared/device.h)
#define H_SUBJECT_PRIV_INSPECT  (1u << 7)   // system_open: look at the whole system
#define H_SUBJECT_PRIV_ALL      0xFFu
#define H_SUBJECT_PATH_READ     1u          // open to read, list, run
#define H_SUBJECT_PATH_WRITE    2u          // open to write; make, remove, rename (its directory too)
#define H_SUBJECT_PATH_LIST     4u          // list directories, stat; files stay closed (READ includes it)
#define H_SUBJECT_PATH_ALL      7u
#define H_SUBJECT_MAX_RULES     32
#define H_SUBJECT_NAME_MAX      32
#define H_SUBJECT_SET_IDENTITY  1u          // flags of h_subject_args_t

typedef struct h_subject_rule {
    uint64_t path;              // const char *, absolute. A rule with less than the one around
                                // it needs plain 8.3 names (else EINVAL: FAT has aliases)
    uint32_t rights;            // H_SUBJECT_PATH_*
    uint32_t reserved;
} h_subject_rule_t;

typedef struct h_subject_args {
    uint32_t size;              // sizeof(h_subject_args_t)
    uint32_t flags;             // H_SUBJECT_SET_IDENTITY
    int32_t parent;             // H_INVALID: the caller's subject
    uint32_t privs;             // those the parent doesn't have are dropped
    uint64_t badge;
    uint64_t rules;             // h_subject_rule_t[nrules]
    uint32_t nrules;
    uint32_t reserved;
    char name[H_SUBJECT_NAME_MAX];
} h_subject_args_t;

/*
 * The system object (kernel/proc/info.c): what a program looks at the whole machine
 * through. system_open needs H_SUBJECT_PRIV_INSPECT, after it the handle is enough
 * (a program can be given one): object_query with the topics of the system
 * (object_info.h), subscriptions to its news, and process_open(system, pid): a handle to a process that runs, of
 * those the caller's subject controls (EACCES).
 */
#define H_RIGHTS_SYSTEM     (H_RIGHT_READ | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER | H_RIGHT_WAIT)

#define H_SPAWN_MAX_HANDLES 64
#define H_SPAWN_NEW_PGROUP  1u      // h_process_spawn flags
#define H_SPAWN_NEW_SESSION 2u

#define H_TASK_EXITED       1       // flags of mx_process_info_t, mx_thread_info_t: it has ended (TERMINATED)
#define H_TASK_NEW          2       // it hasn't started

#ifndef __MYOS_KERNEL__
/*
 * The calls (lib/libmyos/handle.c): -1 and errno on error, like the POSIX ones.
 * Timeouts are relative, in nanoseconds: < 0 forever (H_TIMEOUT_INFINITE),
 * 0 only checks. Waits end with ETIMEDOUT, EINTR (a signal handler ran) or
 * ECANCELED: another thread closed a handle being waited on, or moved it
 * (channel write) or replaced it (h_replace); its observed / pending signals
 * then have H_SIGNAL_HANDLE_CLOSED.
 */
int h_close(int h);
int h_duplicate(int h, uint32_t rights);    // a new handle (rights subset, or H_RIGHT_SAME_RIGHTS)
int h_replace(int h, uint32_t rights);      // the same, h is closed (needs no DUPLICATE right)
int h_wait_one(int h, uint32_t signals, int64_t timeout_ns, uint32_t *observed);
int h_wait_many(h_wait_item_t *items, int count, int64_t timeout_ns);   // satisfied items
int h_signal(int h, uint32_t clear, uint32_t set);
int h_info(int h, mx_object_info_t *info);
// A whole list the kernel gives about an object (object_info.h): malloc'ed, free it. NULL: errno
void *h_query_list(int h, uint32_t topic, uint32_t *count);
int h_event_create(uint32_t flags);         // flags 0
int h_timer_create(uint32_t flags);         // flags 0
int h_timer_set(int h, int64_t deadline_ns, int64_t period_ns, uint32_t flags);
int h_timer_cancel(int h);
int64_t h_timer_ack(int h);                 // times it fired since the last ack
int h_channel_create(uint32_t flags, int out[2]);   // flags 0
int h_channel_write(int h, const void *bytes, uint32_t nbytes, const int32_t *handles, uint32_t nhandles);
int h_channel_read(int h, void *bytes, uint32_t nbytes, int32_t *handles, uint32_t nhandles,
                   uint32_t *actual_bytes, uint32_t *actual_handles);
int h_vmo_from_fd(int fd);

int h_vmo_create(uint64_t size, uint32_t flags);    // flags 0
int64_t h_vmo_read(int h, void *buf, uint64_t off, uint64_t len);   // bytes read (short at the end)
int64_t h_vmo_write(int h, const void *buf, uint64_t off, uint64_t len);
int h_vmo_get_size(int h, uint64_t *size);
// MAP_FAILED and errno on error. flags: 0 or MAP_FIXED; off page aligned,
// off + len inside the object (its size rounded up to a page)
void *h_vmo_map(int h, void *addr, uint64_t len, int prot, int flags, uint64_t off);
/*
 * The fd <-> handle bridge. h_from_fd: a handle (H_TYPE_FD) to the open file
 * of fd; the fd stays open and both share the file (offset, flags), like dup.
 * rights: a subset of H_RIGHTS_FD + READ/WRITE as the file was opened, or
 * H_RIGHT_SAME_RIGHTS for all of them. Its signals follow poll: READABLE
 * (POLLIN), WRITABLE (POLLOUT), PEER_CLOSED (POLLHUP), ERROR (POLLERR), so
 * h_wait_many waits on pipes, terminals and sockets beside other handles.
 * fd_from_h: a new fd for the file of an H_TYPE_FD handle (flags: O_CLOEXEC);
 * the handle stays. Needs DUPLICATE and READ/WRITE for each access the file
 * was opened with (EACCES); another type EINVAL.
 */
int h_from_fd(int fd, uint32_t rights);
int fd_from_h(int h, int flags);
// Processes and threads (see above)
int h_process_self(void);
int h_thread_self(void);
int h_process_spawn(const char *path, char *const argv[], char *const envp[],
                    const int32_t *handles, uint32_t nhandles, uint32_t flags);
int h_process_kill(int h);
int h_process_info(int h, mx_process_info_t *info);
int h_thread_info(int h, mx_thread_info_t *info);
// The handles h_process_spawn gave this program: how many (copies at most max)
int h_startup_handles(int32_t *out, uint32_t max);
#endif

#ifdef __cplusplus
}
#endif

#endif
