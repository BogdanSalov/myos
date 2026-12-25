#ifndef PROC_SIGNAL_H
#define PROC_SIGNAL_H

#include <types.h>
#include <arch/x86_64/idt.h>
#include <proc/proc.h>
#include <shared/signal.h>

// Sends a signal to a process (1 if it exists and can get signals)
int proc_signal(process_t *p, int sig);
// To a pid, or to the group -pid if pid < 0: how many processes got it
int proc_signal_pid(int pid, int sig);
// kill(pid <= 0): the group -pid, only the processes the caller's subject
// controls. 0, -ESRCH (no such group), -EPERM (none of them is the caller's)
int proc_signal_group(int pid, int sig);
// A signal is waiting that thread t doesn't block (sent to t or to its process):
// its waits end (EINTR)
int thread_sig_waiting(thread_t *t);
// Something must interrupt the waits of thread t: its process killed or a signal
int thread_interrupted(thread_t *t);
// The same for a process: for the current one its running thread, else the main one
int proc_interrupted(process_t *p);
// t must exit: its process is killed or ends, or another of its threads runs exec
int thread_must_exit(thread_t *t);
// The threads of p stop waiting and get to a safe point (kill, exit_group, exec)
void proc_wake_threads(process_t *p);
// tgkill (tgid > 0) / tkill (tgid 0): 0 or -errno
int thread_signal_tid(int tgid, int tid, int sig);
// Before returning to user mode: runs the handler of a waiting signal (changes r)
void proc_deliver_signals(struct regs *r);
// The same at the end of system call nr that returned -EINTR (restart >= 0: it
// may start again, SA_RESTART): rip goes back to the syscall instruction
void proc_deliver_signals_restart(struct regs *r, int restart);
// rt_sigsuspend: waits with mask until a signal comes (-EINTR); the old mask comes back
// after the handler
int proc_sigsuspend(uint64_t mask);
// rt_sigtimedwait: takes a signal of set (blocked ones), waits up to timeout_ns
// (0: no limit, -1: only checks). The signal, -EAGAIN after the timeout, -EINTR
int proc_sigtimedwait(uint64_t set, int64_t timeout_ns);
// pause(): until a signal is handled (-EINTR)
int proc_pause(void);
// sigaltstack(ss, old) with the user rsp of the call: 0 or -errno
int proc_sigaltstack(uint64_t ss, uint64_t old, uint64_t user_rsp);
// Signals waiting and blocked by the calling thread (rt_sigpending)
uint64_t proc_sigpending(void);
// System call sigreturn: back from a handler
void proc_sigreturn(struct regs *r);
// A program error (exception): 1 if the program catches the signal (r changed)
int proc_fault_signal(struct regs *r, int sig);
// The alarms of the processes (timer)
void proc_check_alarm(process_t *p, uint64_t now);
// Exit code of a program ended by a signal
#define EXIT_SIGNALED(sig)  (-1000 - (sig))

#endif
