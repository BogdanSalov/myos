/*
 * Handles and kernel objects, the primary API of the kernel: events, timers, channels,
 * memory objects, ports, processes and threads, subjects, init's service registry
 */

#include "objtest.h"

const test_group_t test_groups[] = {
    { "handles", test_handles, 0 },
    { "handle-fd", test_handle_fd, 0 },
    { "inspect", test_inspect, 0 },
    { "timers", test_timer, 0 },
    { "channels", test_channels, 0 },
    { "waits", test_wait_cancel, 0 },
    { "vmo", test_vmos, 0 },
    { "steps", test_process_steps, 0 },
    { "libsys", test_libsys_helpers, 0 },
    { "registry", test_registry, 0 },
    { "ports", test_ports, 0 },
    { "events", test_events, 0 },
    { "tasks", test_tasks, 0 },
    { "subjects", test_subjects, 0 },
    { 0 }
};

const test_mode_t test_modes[] = {
    { "hexec", mode_hexec },
    { "htask", mode_htask },
    { "subject", mode_subject },
    { 0 }
};
