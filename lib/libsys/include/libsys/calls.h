#ifndef LIBSYS_CALLS_H
#define LIBSYS_CALLS_H

#include <libsys/types.h>
#include <libsys/status.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * libsys calls. Naming: mx_<object>_<action>, where object is the kind of
 * kernel object (handle, object = any object, event, timer, channel, vmo, surface,
 * process, thread, port, counter, waitset) and action a verb (create, close, read, wait_one,
 * get_info...). Every call returns an mx_status_t; what it makes or finds
 * comes back through out pointers, which are the last arguments (they may be
 * NULL where noted). Timeouts are relative (MX_MSEC(100), MX_TIME_INFINITE).
 */

// --- Handles (any type) --------------------------------------------------
// Closing MX_HANDLE_INVALID does nothing and returns MX_OK
mx_status_t mx_handle_close(mx_handle_t h);
// A new handle to the same object with rights (a subset, or MX_RIGHT_SAME_RIGHTS)
mx_status_t mx_handle_duplicate(mx_handle_t h, mx_rights_t rights, mx_handle_t *out);
// The same, and h is closed (needs no MX_RIGHT_DUPLICATE)
mx_status_t mx_handle_replace(mx_handle_t h, mx_rights_t rights, mx_handle_t *out);

// --- Objects (any type) --------------------------------------------------
// Waits until (signals & waitfor) != 0; observed (or NULL) gets the signals
// also on MX_ERR_TIMED_OUT
mx_status_t mx_object_wait_one(mx_handle_t h, mx_signals_t waitfor, mx_duration_t timeout,
                               mx_signals_t *observed);
// Waits for any of count (1..MX_WAIT_MANY_MAX) items; each item's pending gets its signals
mx_status_t mx_object_wait_many(mx_wait_item_t *items, uint32_t count, mx_duration_t timeout);
// Clears, then sets signals (events: MX_SIGNAL_SIGNALED; any object: MX_SIGNAL_USER*).
// One system call: safe in a signal handler
mx_status_t mx_object_signal(mx_handle_t h, mx_signals_t clear, mx_signals_t set);
// signal (h MX_HANDLE_INVALID: none) and wait_many in one call: answer and wait
// for the next request, or ask and wait for the answer. Who the signal wakes gets this
// CPU when the caller sleeps, without an interrupt to another one. Items with
// MX_WAIT_CLEAR have the signals that ended the wait cleared
mx_status_t mx_object_signal_wait(mx_handle_t h, mx_signals_t clear, mx_signals_t set,
                                  mx_wait_item_t *items, uint32_t count, mx_duration_t timeout);
mx_status_t mx_object_get_info(mx_handle_t h, mx_object_info_t *out);
// Rights granted to this handle, not the object's maximum rights.
mx_status_t mx_handle_get_rights(mx_handle_t h, mx_rights_t *out);

/*
 * --- Event ----------------------------------------------------------------
 * Only signals: a program sets and clears them (mx_object_signal), or the kernel
 * sets them when something happens to an object the event is subscribed to.
 *
 * subscribe: each time h announces one of signals (news like MX_SIGNAL_CHANGED, or
 * a state; one that is there already counts), the event gets set (MX_SIGNAL_SIGNALED,
 * MX_SIGNAL_USER*) and keeps it until it is cleared. Nothing is missed while the
 * program is busy, and every subscriber has an event of its own:
 *
 *     mx_event_create(0, &event);
 *     mx_event_subscribe(event, directory, MX_SIGNAL_CHANGED, MX_SIGNAL_SIGNALED);
 *     for(;;) {
 *         mx_object_signal(event, MX_SIGNAL_SIGNALED, 0);     // clear first, then look
 *         read_it(directory);
 *         mx_object_wait_one(event, MX_SIGNAL_SIGNALED, MX_TIME_INFINITE, NULL);
 *     }
 *
 * One event can follow many objects, each with a USER bit of its own; a wait
 * set or a port takes it like any other handle. MX_RIGHT_SIGNAL on the event,
 * MX_RIGHT_WAIT on h. The subscription belongs to the handle h: subscribing it again
 * replaces the old one, unsubscribe (MX_ERR_NOT_FOUND: none), closing or moving h
 * ends it. MX_ERR_NOT_SUPPORTED: h has no such news; MX_ERR_LOOP: h is a port or has
 * subscriptions itself, wait for it instead
 */
mx_status_t mx_event_create(uint32_t options, mx_handle_t *out);    // options 0
mx_status_t mx_event_subscribe(mx_handle_t event, mx_handle_t h, mx_signals_t signals, mx_signals_t set);
mx_status_t mx_event_unsubscribe(mx_handle_t event, mx_handle_t h);

/*
 * --- Timer ----------------------------------------------------------------
 * MX_SIGNAL_SIGNALED when it fires. set arms it (again) at deadline (a point
 * of mx_clock_get_monotonic, or from now with MX_TIMER_RELATIVE), then every
 * period if period > 0 (>= MX_TIMER_MIN_PERIOD). ack: how many times it fired
 * since the last ack (0: not yet), clears SIGNALED. cancel disarms it
 */
mx_status_t mx_timer_create(uint32_t options, mx_handle_t *out);    // options 0
mx_status_t mx_timer_set(mx_handle_t h, mx_time_t deadline, mx_duration_t period,
                         uint32_t options);
mx_status_t mx_timer_start_once(mx_handle_t h, mx_duration_t after);      // fires once, after that
mx_status_t mx_timer_cancel(mx_handle_t h);
mx_status_t mx_timer_ack(mx_handle_t h, uint64_t *count);           // count may be NULL

/*
 * --- Port -----------------------------------------------------------------
 * One wait for any number of objects. bind tells the port once which signals of
 * h matter and a key to know it by (again: changes them); wait gives a packet for each
 * object that has them now, up to max (at most MX_PORT_WAIT_MAX). What a wait
 * costs depends on how many objects changed, not on how many are bound. options:
 * 0, MX_PORT_EDGE, MX_PORT_ONCE (libsys/types.h). A binding ends with
 * unbind or when its handle is closed or moved, and keeps no object alive. queue
 * sends a packet of the program's own (key and data; MX_ERR_SHOULD_WAIT:
 * MX_PORT_MAX_QUEUED are waiting).
 * Several threads may wait at one port, each change wakes one of them. A port is
 * READABLE when a wait would give something, so it can be bound to another port
 * (MX_ERR_LOOP: in a circle, or more than MX_PORT_MAX_NESTING in a row)
 */
mx_status_t mx_port_create(uint32_t options, mx_handle_t *out);     // options 0
mx_status_t mx_port_bind(mx_handle_t port, mx_handle_t h, uint64_t key, mx_signals_t signals,
                         uint32_t options);
mx_status_t mx_port_unbind(mx_handle_t port, mx_handle_t h);
mx_status_t mx_port_queue(mx_handle_t port, const mx_port_packet_t *packet);
mx_status_t mx_port_wait(mx_handle_t port, mx_duration_t timeout, mx_port_packet_t *out, uint32_t max,
                         uint32_t *count);

/*
 * --- Counter --------------------------------------------------------------
 * A number another thread or process adds to, for telling how much there is to do.
 * take gives it and makes it 0, or takes 1 of it (MX_COUNTER_ONE). READABLE: not 0.
 * MX_ERR_SHOULD_WAIT: take at 0, add past MX_COUNTER_MAX (WRITABLE after the next take)
 */
mx_status_t mx_counter_create(uint64_t value, uint32_t options, mx_handle_t *out);  // options 0
mx_status_t mx_counter_add(mx_handle_t h, uint64_t n);
mx_status_t mx_counter_take(mx_handle_t h, uint32_t options, uint64_t *value);      // value may be NULL

/*
 * --- Channel --------------------------------------------------------------
 * Two ends; a message (up to MX_CHANNEL_MAX_BYTES bytes and
 * MX_CHANNEL_MAX_HANDLES handles) written to one is read whole from the other,
 * in order. Written handles leave the writer (each needs MX_RIGHT_TRANSFER; a
 * failed write keeps them all). read: MX_ERR_SHOULD_WAIT when empty,
 * MX_ERR_PEER_CLOSED when empty and the peer is gone, MX_ERR_BUFFER_TOO_SMALL
 * (the message stays, the actual sizes are returned). actual_* may be NULL
 */
mx_status_t mx_channel_create(uint32_t options, mx_handle_t *out0, mx_handle_t *out1);
mx_status_t mx_channel_write(mx_handle_t h, const void *bytes, uint32_t num_bytes,
                             const mx_handle_t *handles, uint32_t num_handles);
mx_status_t mx_channel_read(mx_handle_t h, void *bytes, uint32_t num_bytes,
                            mx_handle_t *handles, uint32_t num_handles,
                            uint32_t *actual_bytes, uint32_t *actual_handles);
// Waits for a message (or the peer to close) up to timeout, then reads it
mx_status_t mx_channel_read_wait(mx_handle_t h, void *bytes, uint32_t num_bytes,
                                 mx_handle_t *handles, uint32_t num_handles,
                                 mx_duration_t timeout,
                                 uint32_t *actual_bytes, uint32_t *actual_handles);
// Writes a request and reads the next message as its reply (one call in
// flight on the channel at a time: there are no transaction ids)
mx_status_t mx_channel_call(mx_handle_t h, const mx_channel_call_args_t *args, mx_duration_t timeout,
                            uint32_t *actual_bytes, uint32_t *actual_handles);

/*
 * --- VMO: shared memory --------------------------------------------------
 * Zeroed memory of a fixed size (up to MX_VMO_MAX_SIZE). read/write: actual
 * (may be NULL) is short at the end. map: options = MX_VM_PERM_* (each needs
 * the right: READ, WRITE; and MX_RIGHT_MAP) | MX_VM_SPECIFIC (at addr);
 * offset page aligned. Every mapping, in any process, sees the same pages
 * and keeps them after the handles are closed; munmap removes one. Pages are
 * allocated when first used, also through a mapping.
 * create_child: options MX_VMO_CHILD_SNAPSHOT. A new object with what [offset,
 * offset + len) holds now (READ and DUPLICATE); later writes to one are not seen
 * in the other. The pages are shared until then. offset page aligned, len too
 * unless it ends at the object's end. MX_ERR_BUSY: pinned for a device;
 * MX_ERR_INVALID_ARGS: device or contiguous memory
 */
mx_status_t mx_vmo_create(uint64_t size, uint32_t options, mx_handle_t *out);
mx_status_t mx_vmo_read(mx_handle_t h, void *buf, uint64_t offset, uint64_t len,
                        uint64_t *actual);
mx_status_t mx_vmo_write(mx_handle_t h, const void *buf, uint64_t offset, uint64_t len,
                         uint64_t *actual);
mx_status_t mx_vmo_get_size(mx_handle_t h, uint64_t *size);
mx_status_t mx_vmo_create_child(mx_handle_t h, uint32_t options, uint64_t offset, uint64_t len,
                                mx_handle_t *out);
mx_status_t mx_vmo_map(mx_handle_t h, void *addr, uint64_t offset, uint64_t len,
                       uint32_t options, void **out);

/*
 * --- Surface: pixels in a VMO ----------------------------------------------
 * create describes the start of vmo (READ, WRITE and MAP rights; at least
 * stride * height bytes) as width x height pixels; the surface keeps the VMO.
 * get_vmo: a handle to it with rights, at most those of both the surface
 * handle and the VMO handle it was made from
 */
mx_status_t mx_surface_create(mx_handle_t vmo, uint32_t width, uint32_t height, uint32_t stride,
                              uint32_t format, mx_handle_t *out);
mx_status_t mx_surface_get_vmo(mx_handle_t surface, mx_rights_t rights, mx_handle_t *out);
mx_status_t mx_surface_get_info(mx_handle_t surface, mx_surface_info_t *out);

/*
 * --- File descriptors <-> handles ----------------------------------------
 * from_fd: a handle (MX_OBJ_TYPE_FD) to fd's open file; the fd stays, both
 * share the file. rights: a subset of MX_RIGHTS_FD + READ/WRITE as opened, or
 * MX_RIGHT_SAME_RIGHTS. Its signals follow poll (READABLE, WRITABLE,
 * PEER_CLOSED, ERROR), so pipes, terminals and sockets can be waited on
 * beside other handles. to_fd: a new fd for it (options 0 or MX_FD_CLOEXEC)
 */
mx_status_t mx_handle_from_fd(int fd, mx_rights_t rights, mx_handle_t *out);
mx_status_t mx_handle_to_fd(mx_handle_t h, uint32_t options, int *out);

/*
 * --- Processes and threads ------------------------------------------------
 * spawn starts the program path (argv, envp NULL-terminated; argv NULL: just
 * the path; envp NULL: the default environment) without fork, in the
 * caller's directory and process group (options MX_SPAWN_NEW_PGROUP: its own
 * group; MX_SPAWN_NEW_SESSION: its own session, with the terminal on fd 0 as
 * its controlling terminal) with its descriptors 0-2 and exactly the handles listed: they move
 * to the child (MX_RIGHT_TRANSFER; on error none moves), which finds them
 * with mx_process_get_startup_handles. The handle gets MX_SIGNAL_TERMINATED
 * when it ends; once ended with no handle left the kernel reaps it.
 * kill (MX_RIGHT_DESTROY) ends it like SIGKILL
 */
mx_status_t mx_process_self(mx_handle_t *out);
mx_status_t mx_thread_self(mx_handle_t *out);
mx_status_t mx_process_spawn(const char *path, char *const argv[], char *const envp[],
                             const mx_handle_t *handles, uint32_t num_handles,
                             uint32_t options, mx_handle_t *out);
mx_status_t mx_process_kill(mx_handle_t h);
mx_status_t mx_process_get_info(mx_handle_t h, mx_process_info_t *out);
mx_status_t mx_thread_get_info(mx_handle_t h, mx_thread_info_t *out);
// Waits until it ends, then status (may be NULL) gets its exit status
// (MX_WAIT_EXITED, MX_WAIT_EXIT_CODE...)
mx_status_t mx_process_wait(mx_handle_t h, mx_duration_t timeout, int32_t *status);
// The handles spawn gave this program, in order: count gets how many there
// are, out gets at most max of them
mx_status_t mx_process_get_startup_handles(mx_handle_t *out, uint32_t max, uint32_t *count);
// Startup handle number i, MX_HANDLE_INVALID if there is none
mx_handle_t mx_startup_handle(uint32_t i);

/*
 * --- Processes made step by step --------------------------------------------
 * What spawn does in one call, for programs that build the memory of another
 * one themselves (loaders, fork-like copies, sandboxes).
 * process_create: an empty process that doesn't run and that nobody sees yet, for subject
 * (MX_HANDLE_INVALID: the caller's; else MX_RIGHT_WRITE). name: for lists of processes.
 * Two handles: the process (MX_RIGHTS_PROCESS | MX_RIGHT_WRITE) and its address space.
 * aspace_map: maps a VMO there, like mx_vmo_map; with MX_VM_SPECIFIC from
 * MX_ASPACE_MIN up. A private copy: mx_vmo_create_child first. unmap, protect
 * (options MX_VM_PERM_*): whole pages. They work while the process runs too, and
 * give MX_ERR_BAD_STATE once it ended or ran exec.
 * process_start: its first thread runs with args->regs. From then on it is like a
 * spawned process: a child of the caller in its directory and process group, reaped
 * when it ended and no handle is left. Closing the last handle before that, or
 * mx_process_kill, ends it.
 * thread_create: a thread that doesn't run yet in process (MX_RIGHT_WRITE;
 * MX_HANDLE_INVALID: the caller's), thread_start runs it. No C library knows
 * about it: it has the registers given and ends with the exit system call.
 * MX_ERR_BAD_STATE: started already, or its process hasn't or has ended
 */
mx_status_t mx_process_create(const char *name, uint32_t options, mx_handle_t subject,
                              mx_handle_t *process, mx_handle_t *aspace);
mx_status_t mx_process_start(mx_handle_t process, const mx_process_start_args_t *args);
mx_status_t mx_aspace_map(mx_handle_t aspace, mx_handle_t vmo, uint64_t addr, uint64_t offset, uint64_t len,
                          uint32_t options, uint64_t *out);
mx_status_t mx_aspace_unmap(mx_handle_t aspace, uint64_t addr, uint64_t len);
mx_status_t mx_aspace_protect(mx_handle_t aspace, uint64_t addr, uint64_t len, uint32_t options);
mx_status_t mx_thread_create(mx_handle_t process, mx_handle_t *out);
mx_status_t mx_thread_start(mx_handle_t thread, const mx_thread_regs_t *regs);

// mx_spawn: starts a process with an optional initial working directory.
// cwd is resolved by the kernel relative to the caller's cwd (or as absolute);
// NULL inherits the caller's cwd. This is launch-time state, not a process-wide
// chdir, and does not alter the caller. The internal representation is kept
// behind this API so it can later become a directory capability.
typedef struct mx_spawn {
    const char *path;
    char *const *argv;
    char *const *envp;
    const mx_handle_t *handles;
    uint32_t num_handles;
    uint32_t options;        // MX_SPAWN_*
    const char *cwd;                // NULL: the caller's directory
} mx_spawn_t;
// A non-NULL cwd selects the child's initial working directory only.
mx_status_t mx_spawn(const mx_spawn_t *s, mx_handle_t *out);
// The same with the child in subject (MX_RIGHT_WRITE; the handle stays the
// caller's). MX_HANDLE_INVALID: the caller's subject, like mx_spawn
mx_status_t mx_spawn_as(const mx_spawn_t *s, mx_handle_t subject, mx_handle_t *out);

/*
 * --- Subjects: on whose behalf programs run --------------------------------
 * Every process belongs to one subject and its children get the same. A
 * subject says which files its programs can use (rules: the longest path
 * prefix decides, no rule: refused, no rules at all: no limit) and which
 * privileges they have (MX_PRIV_*). It has a name and a badge, a number whose
 * meaning is up to the programs (authd: uid in the low 32 bits, gid in the
 * high ones). There are no users in the kernel.
 *
 * create derives one from parent (MX_HANDLE_INVALID: the caller's own; else
 * MX_RIGHT_WRITE). The new subject never can more than its parent, whatever
 * it is given: MX_PRIV_* the parent lacks are dropped, paths it can't use stay
 * closed. So any program may run another one with less than it has itself.
 * MX_SUBJECT_SET_IDENTITY gives it badge and name (parent with
 * MX_PRIV_IDENTITY, else MX_ERR_NOT_PERMITTED), without it they are the
 * parent's. A rule that closes what the rule around it opens needs plain 8.3
 * names in its path (MX_ERR_INVALID_ARGS): FAT knows long ones by a second name.
 *
 * Signals, process_open, /proc/<pid> and terminals
 * (/dev/pts) of another subject are open only to the subjects it was derived from
 */
typedef struct mx_subject_rule {
    const char *path;               // absolute
    uint32_t rights;                // MX_PATH_*, 0: closed
    uint32_t reserved;
} mx_subject_rule_t;

typedef struct mx_subject_args {
    uint32_t size;                  // set by mx_subject_create
    uint32_t options;               // MX_SUBJECT_SET_IDENTITY
    mx_handle_t parent;
    uint32_t privs;                 // MX_PRIV_*
    uint64_t badge;
    const mx_subject_rule_t *rules;
    uint32_t num_rules;             // <= MX_SUBJECT_MAX_RULES
    uint32_t reserved;
    char name[MX_SUBJECT_NAME_MAX];
} mx_subject_args_t;

mx_status_t mx_subject_self(mx_handle_t *out);
mx_status_t mx_subject_create(const mx_subject_args_t *args, mx_handle_t *out);
// MX_RIGHT_READ; MX_HANDLE_INVALID: the caller's own subject
mx_status_t mx_subject_get_info(mx_handle_t subject, mx_subject_info_t *out);

/*
 * --- Wait set: a list of (handle, signals, cookie) for event loops --------
 * Up to MX_WAIT_MANY_MAX entries (add: MX_ERR_NO_RESOURCES when full,
 * MX_ERR_ALREADY_EXISTS for a handle already in it). wait: count gets how
 * many results were written (the handles whose signals came, in the order
 * they were added); a handle closed while in the set makes the wait fail
 * with MX_ERR_BAD_HANDLE: remove it first. An empty set only sleeps
 * (MX_ERR_TIMED_OUT; MX_ERR_INVALID_ARGS with no timeout)
 */
typedef struct mx_wait_result {
    mx_handle_t handle;
    mx_signals_t pending;           // all its signals now
    uint64_t cookie;
} mx_wait_result_t;

typedef struct mx_waitset {
    uint32_t count;
    mx_wait_item_t items[MX_WAIT_MANY_MAX];
    uint64_t cookies[MX_WAIT_MANY_MAX];
} mx_waitset_t;

void mx_waitset_init(mx_waitset_t *ws);
mx_status_t mx_waitset_add(mx_waitset_t *ws, mx_handle_t h, mx_signals_t waitfor, uint64_t cookie);
mx_status_t mx_waitset_modify(mx_waitset_t *ws, mx_handle_t h, mx_signals_t waitfor);
mx_status_t mx_waitset_remove(mx_waitset_t *ws, mx_handle_t h);
mx_status_t mx_waitset_wait(mx_waitset_t *ws, mx_duration_t timeout, mx_wait_result_t *out,
                            uint32_t max, uint32_t *count);

/*
 * --- Questions ------------------------------------------------------------
 * query: what the kernel tells about an object. topic: MX_INFO_* of object_info.h,
 * which also says for which type of object it is and what record it gives.
 * buf gets one record, or as many of a list as fit in size bytes; actual: how many it got,
 * avail: how many there are now (more than actual: again with more room). Both may be
 * NULL. MX_RIGHT_READ (MX_INFO_OBJECT: none); MX_HANDLE_INVALID: the caller's own
 * process or subject. MX_ERR_BUFFER_TOO_SMALL: no room for the one record,
 * MX_ERR_BAD_STATE: about a process that has not started or is gone.
 * The mx_*_get_info calls are the same for one topic each.
 *
 * system_open: the object of the whole machine (memory, CPUs, processes, disks...),
 * MX_PRIV_INSPECT. process_open: a process that runs, by its pid, with
 * MX_RIGHTS_PROCESS. MX_ERR_NOT_FOUND; MX_ERR_ACCESS_DENIED: neither the caller's subject
 * nor one derived from it
 */
mx_status_t mx_object_query(mx_handle_t h, uint32_t topic, void *buf, uint64_t size,
                            uint32_t *actual, uint32_t *avail);
mx_status_t mx_system_open(mx_handle_t *out);
mx_status_t mx_process_open(mx_handle_t system, int32_t pid, mx_handle_t *out);
// "event", "channel"... ("?" for an unknown type); and back (MX_ERR_INVALID_ARGS)
const char *mx_obj_type_name(mx_obj_type_t type);
mx_status_t mx_obj_type_from_name(const char *name, mx_obj_type_t *out);

/*
 * --- Input devices ------------------------------------------------------
 * connect: a new connection to a kernel input device (MX_INPUT_KEYBOARD,
 * MX_INPUT_MOUSE; MX_ERR_NOT_FOUND past the last one), options 0. It is a
 * channel: the device writes its events to it (whole messages of
 * kernel/include/shared/input.h, the first one INPUT_MSG_INFO); writing to it asks
 * for the INFO again or injects events. seatd is the one that connects;
 * sessions get the events from it (lib/libseat/include/seat.h)
 */
mx_status_t mx_input_connect(uint32_t device, uint32_t options, mx_handle_t *out);

/*
 * --- Network control ------------------------------------------------------
 * connect: a new channel to the kernel's network stack (MX_NET_CONTROL:
 * every message written is a request whose reply is queued before the write
 * returns; MX_NET_EVENTS: the kernel writes state change events to it),
 * options 0. The messages are kernel/include/shared/net/netctl.h; netd is
 * the one that connects, programs ask netd (lib/libnetd)
 */
mx_status_t mx_net_connect(uint32_t kind, uint32_t options, mx_handle_t *out);

/*
 * --- Random numbers ------------------------------------------------------
 * draw: len bytes of the kernel CRNG (ChaCha20, seeded from the entropy pool);
 * waits until the pool was seeded once (only early in boot without a CPU
 * generator), MX_ERR_INTERRUPTED if a signal came meanwhile.
 * add_entropy: up to MX_CPRNG_ADD_ENTROPY_MAX bytes mixed into the pool (no
 * entropy is credited for them)
 */
#define MX_CPRNG_ADD_ENTROPY_MAX    256
mx_status_t mx_cprng_draw(void *buf, uint64_t len);
mx_status_t mx_cprng_add_entropy(const void *buf, uint64_t len);

// --- Time ----------------------------------------------------------------
mx_status_t mx_clock_get_monotonic_status(mx_time_t *out);
mx_time_t mx_clock_get_monotonic(void);     // CLOCK_MONOTONIC in ns; 0 on error
mx_time_t mx_deadline_after(mx_duration_t delay); // saturating monotonic deadline
mx_status_t mx_nanosleep(mx_duration_t d);  // MX_ERR_INTERRUPTED if a signal handler ran

#ifdef __cplusplus
}
#endif

#endif
