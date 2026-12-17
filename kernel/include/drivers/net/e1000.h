#ifndef DRIVERS_NET_E1000_H
#define DRIVERS_NET_E1000_H

/*
 * Intel 8254x / 82574 gigabit Ethernet (kernel/drivers/net/e1000.c): QEMU -device e1000
 * (82540EM, polled: no MSI) or -device e1000e (82574L, MSI). Each card it
 * finds becomes a network device eth0, eth1... (up to 4), registered down
 */
void e1000_init();

#endif
