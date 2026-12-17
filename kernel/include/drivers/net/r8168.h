#ifndef DRIVERS_NET_R8168_H
#define DRIVERS_NET_R8168_H

/*
 * Realtek RTL8111/8168 gigabit Ethernet (kernel/drivers/net/r8168.c), PCI 10ec:8168.
 * Each card it finds becomes a network device eth0, eth1... (up to 4),
 * registered down. MSI if the APIC is on, else polled
 */
void r8168_init();

#endif
