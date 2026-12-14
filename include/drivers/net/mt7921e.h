#ifndef DRIVERS_NET_MT7921E_H
#define DRIVERS_NET_MT7921E_H

/* Register the MediaTek MT7921E PCIe device driver. */
void mt7921e_init(void);
/* Called after vfs_mount_boot(), when firmware files can be opened. */
void mt7921e_firmware_init(void);

#endif
