// The groups and modes of proctest, and what its files share

#ifndef PROCTEST_H
#define PROCTEST_H

#include "../common/test.h"

void test_spawn(void);
void test_fork(void);
void test_ids(void);
void test_env(void);
void test_exec(void);
void test_signals(void);
void test_abi(void);
void test_sysinfo(void);
void test_stack(void);
void test_float(void);
void test_init(void);

int mode_spin(int argc, char **argv);
int mode_catch(int argc, char **argv);
int mode_segv(int argc, char **argv);
int mode_fpe(int argc, char **argv);
int mode_noint(int argc, char **argv);
int mode_getenv(int argc, char **argv);
int mode_fpu(int argc, char **argv);
int mode_overflow(int argc, char **argv);
int mode_execargs(int argc, char **argv);
int mode_execargc(int argc, char **argv);
int mode_execcwd(int argc, char **argv);
int mode_execready(int argc, char **argv);

int deep(int n);        // recursion, about 1 KB of stack for each of n calls: the sum of (char) 1..n
int ymm_across_syscall(long nr, long arg1, long arg2, long *ret);

#endif
