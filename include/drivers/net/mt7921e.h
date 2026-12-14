#ifndef DRIVERS_NET_MT7921E_H
#define DRIVERS_NET_MT7921E_H

#include <drivers/net/mt7921e_mcu.h>

/* Register the MediaTek MT7921E PCIe device driver. */
void mt7921e_init(void);
/* Called after vfs_mount_boot(), when firmware files can be opened. */
void mt7921e_firmware_init(void);
/* True only after firmware is running and NIC capabilities were validated. */
int mt7921e_is_ready(void);
int mt7921e_get_capabilities(mt7921e_mcu_capabilities_t *capabilities);

#endif
