# Files

Tests: `fstest`, `ttytest`; ext4 also `make test T=host-ext4` (a minute; needs e2fsprogs). API: `include/fs/vfs.h`.

- `vfs.c`: mounts by longest prefix, vnodes, `vfile_t`; paths are resolved here, a driver only does `lookup` of one name. One mutex per mount. `vfs_syscalls.c`: the POSIX calls. Symbolic links are followed before the subject's path rules are checked; `..` is textual.
- `vfs_readdir` gives the position after each entry: it must stay valid when others are deleted. An open, empty directory can be deleted everywhere.
- Type flags: `FS_IO_UNLOCKED`, `FS_UNLINK_OPEN`, `FS_NO_HOLES` (gaps are filled with zeros), `FS_PAGE_CACHE`, `FS_LINKS`, `FS_LONG_WRITES` (a long write is cut into 128 KB pieces, others get the mount between them).
- `mount_boot.c`: root choice (`root=`, else the first disk with `/system/bin/sh`), `/proc /dev /tmp`, others at `/mnt/<disk>`, each ext4 at `/mnt/<volume>`.
- `fat.c`: FAT12/16/32 with long names, ASCII only. No links, one name can have several spellings: subject rules compare without case.
- `ext4/`: the filesystem without the kernel around it (`ext4_env_t` gives sectors, memory, time, log). **Keep it free of kernel headers**: the host test builds it too. Mounting writes nothing; the first change sets RECOVER. Automounts don't replay the journal of a volume another system left dirty: it is read only until umount + mount. `ext4_vfs.c` is the glue; the "sync" thread flushes every 5 s. No ext2/ext3.
- `tmpfs.c` (/tmp, /dev/shm, memfd): mappings use the file's own pages.
- `procfs.c`: only formats the records of `object_query` for Linux programs (`root_files[]`, `pid_files[]`); a file is a snapshot made at open.
- `devfs.c`: `devfs_register("dir/x")`.
- `tty.c`: the terminal core of ptys and ttyS0 (Linux termios, sessions, 4 KB queues, `tty_t` never freed); `pty.c` the ptys. `/dev/console` = ttyS0 or the TIOCCONS target. `proc_signal_pid` can't run in an IRQ, so serial input goes through a thread.
- `objfile.c`: a kernel object as an fd (epoll, eventfd, timerfd).
