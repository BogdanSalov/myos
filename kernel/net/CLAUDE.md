# Network

Layers as in Linux; each uses only the interface of the one below: no IP in `core/` or in drivers, no AF_INET in `socket.c`/`unix.c`. Tests: `socktest`, `make test T="net tls wifi"`.

- `netinit.c` starts everything. `core/netbuf.c`: `netbuf_t` = one DMA block with headroom; **a call that takes a netbuf always frees it or passes it on.** `core/dev.c`: `netdev_t`, protocol table, notifiers, timers (`net_timer_register`); the "net" thread polls devices, `netdev_schedule` from an IRQ wakes it.
- `ipv4/`: `devinet.c` addresses, `route.c`, `arp.c`, `ip_input.c`, `ip_output.c`, `icmp.c`, `udp.c`, `ping.c`, `af_inet.c` (sockets of UDP and ping), `tcp.c` (all of TCP; what is not done is listed at its top), `ipconfig.c` (`ip=`, `gw=`; none given: 10.0.2.15 in a virtual machine, DHCP on real hardware).
- TCP locks: `tcp_lock` → `c->lock` → listener's lock; segments are built under the lock and sent by `tcp_flush` after it.
- `socket.c` + `socket_syscalls.c`: generic sockets; only the latter touches user memory. `unix.c`: AF_UNIX streams with fd passing, names are not files.
- `netctl.c` (ABI `include/shared/net/netctl.h`): how netd controls the network, over channels from `net_connect`: requests, and events (`netdev_event_post`). MyOS programs ask netd; the SIOC ioctls are for Linux programs.
- Wi-Fi: a driver fills `netdev_t.wireless` (`include/net/wireless.h`) and posts its own scan and join events.
