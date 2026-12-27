/*
 * Processes: spawn, fork, exec, signals, the system call ABI, stack and registers, init
 */

#include "proctest.h"

const test_group_t test_groups[] = {
    { "spawn", test_spawn, 0 },
    { "fork", test_fork, 0 },
    { "ids", test_ids, 0 },
    { "env", test_env, 0 },
    { "exec", test_exec, 0 },
    { "signals", test_signals, 0 },
    { "abi", test_abi, 0 },
    { "sysinfo", test_sysinfo, 0 },
    { "stack", test_stack, 0 },
    { "float", test_float, 0 },
    { "init", test_init, 0 },
    { 0 }
};

const test_mode_t test_modes[] = {
    { "spin", mode_spin },
    { "catch", mode_catch },
    { "segv", mode_segv },
    { "fpe", mode_fpe },
    { "noint", mode_noint },
    { "getenv", mode_getenv },
    { "fpu", mode_fpu },
    { "overflow", mode_overflow },
    { "execargs", mode_execargs },
    { "execargc", mode_execargc },
    { "execcwd", mode_execcwd },
    { "execready", mode_execready },
    { 0 }
};
