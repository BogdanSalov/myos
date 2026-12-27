# Processes, threads, kernel objects

Tests: `proctest`, `threadtest`, `schedtest`, `objtest`.

## Processes and threads

- `process_t` = resources (address space, fds, signals, session, handles, subject); `thread_t` = what runs. `proc.c` makes every process the same way: `process_new` (unlisted) → files, session, frame → `process_launch`. spawn, fork (`proc_fork`), `mx_process_create` and kernel processes all use it. **What a child should inherit goes into `posix_inherit`, `fd_table_copy`, `thread_copy_context` or `aspace_clone`.**
- exec: other threads stop first (`exec_single_thread`), `program_load` builds the new address space through its objects, then the old one goes. The stack is the Linux/SysV one (argc, argv, envp, auxv).
- End: the last thread runs `exit_release` (handles, fds, mappings) in its own context before `PROC_STOPPED`. Killed threads in user mode are redirected into the kernel by `pick_next` (`proc_exit_redirect`). Children are reaped by waitpid, or by the "reaper" thread when the last handle to them is closed. SIGKILL and default signals to pid 1 are dropped; its end is a panic.
- `clone`: a thread is all of VM|FS|FILES|SIGHAND|THREAD, without CLONE_VM it is a fork. `vfork` copies like fork, the parent waits.
- fd table (`fd.c`): only through `fd_get`/`fd_put`/`fd_install`...; syscalls borrow with `fd_borrow`, released at the end of the call.
- `signal.c`: 1–64, Linux frame, SA_RESTART, sigaltstack. `futex.c`: private key = address, shared key = object + offset.
- `elf.c`: ET_EXEC from 8 MB, ET_DYN moved to 8 MB, the interpreter (musl's ld) right after it; read-only segments come from the page cache.

## Scheduler (`sched.c`, `waitq.c`)

- A run queue per CPU (FIFO, `rq_lock`), balancing by stealing; no priorities. `sched_lock` guards only the process list, pid table, signals and alarms.
- Sleep: the thread sets `blocked` itself; `sched_unblock` takes it 1 → 0 under the queue's lock and picks an idle CPU. A thread woken by a timeout or signal stays on the wait queue until it runs. Never steal a thread with `on_cpu >= 0`.
- `get_proc_by_id` needs `sched_lock`; otherwise `proc_get`/`proc_put`.

## Objects and handles

- `kobject_t` is the first member of every object type (`kobject.c`: references, handles, signals, koid, `describe`). Handle table: `handle.c` (≤ 1024 per process, value with a generation, rights only shrink). ABI: `include/shared/handle.h`; rules for new calls: `lib/libsys/ABI.md`.
- Types: event, timer (`ktimer.c`), channel, VMO, surface, port, counter, process and thread (`task.c`), aspace, subject, device, interrupt, DMA pin, system, and any open file (`vfile_t` is a kobject itself; bridge `handle_fd.c`).
- **Readiness:** whatever can become ready has a `sigsrc_t` and calls `sigsrc_notify(src, bits)` with every change; only observers of those bits wake. poll, select, `h_wait_*`, ports and epoll all stand on it. There is no global poll queue.
- **Something new to subscribe to:** a signal is a state (bits 0-7, 24-31) or news (`H_SIGNAL_NEWS`, bits 8-15: it happened, nothing to look at later). For news: `sigsrc_notify(src, H_SIGNAL_CHANGED)` after the change + `ops->news` of the type; only if CHANGED doesn't say it, a bit of the type (`H_SIGNAL_MOUNTS`: `system_news`). No new call, no payload: the details are a topic of `object_query` or a read. Programs subscribe an event (`event.c`), which remembers; waits and ports refuse news.
- Closing a handle ends the waits on it (`-ECANCELED`). Channel ends can't form cycles (EINVAL on write). An observer, a port binding or a subscription holds no reference.
- `kchannel.h`: a channel whose other end is in the kernel (input devices, netctl). The kernel's end needs no handle.
- epoll, eventfd, timerfd (`fs/`) are thin shims over port, counter, timer.
- `info.c`: `object_query(handle, topic)` is the only way the kernel tells about itself; records in `include/shared/object_info.h` (the topic code contains the record size). A new fact = a field or topic there, written by the part that owns the data, + a line in `fs/procfs.c` if Linux has such a file. Only facts and no text: what follows from them is for `system/bin/diag`.
- `props.c`: `MX_INFO_DRIVER_STATE`, properties by name from `pci_driver_t.inspect`. `waits.c`: what sleeping threads wait for, read from their own stacks (`wait_mutex`, `wait_items`), and their kernel stacks; a new `waitq_reason` belongs into `wait_class`. `latency.c`: always counted, so `latency_add` only where it costs next to nothing.

## Subjects (`subject.c`)

The kernel knows no users. Every process belongs to an immutable subject: privileges, ≤ 32 path rules (longest prefix; READ, WRITE, LIST), name, 64-bit badge (uid/gid by convention of authd and musl). NULL = the system. A child subject can never do more than its parent; running as another = holding its handle. Checks: `subject_privileged`, `subject_path_check` (file calls for the kernel itself: `vfs_open_kernel`), `subject_controls` (signals, `/proc/<pid>`, `process_open`).

## Drivers in user space

`hwdev.c` (device = resources + interrupts, buses in `buses[]`, only PCI today: `drivers/pci/pci_hwdev.c`), `interrupt.c` (MSI only). ABI and rules: `include/shared/device.h`. Last handle closed → interrupts off, DMA off, only then pinned pages are freed. `h_signal_wait` = signal + wait in one call; the woken thread takes this CPU.
