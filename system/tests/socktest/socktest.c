/*
 * Sockets: AF_UNIX, AF_INET over the loopback interface, the kernel's network control
 * channels (the network card is tested by test/net-test.py)
 */

#include "socktest.h"

const test_group_t test_groups[] = {
    { "unix", test_unix, 1 },
    { "tcp", test_tcp, 0 },
    { "inet", test_inet, 0 },
    { "netctl", test_netctl, 0 },
    { 0 }
};

const test_mode_t test_modes[] = {
    { 0 }
};
