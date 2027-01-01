#!/usr/bin/env python3
"""
make test-net: boots MyOS in QEMU with an Intel e1000 whose wire is a UDP
socket (-netdev socket,udp=...), and plays the other host on that wire:
raw Ethernet frames, one per datagram. Checks ARP replies, ping replies,
the ARP queue (a reply to an unknown host waits for its MAC, then goes),
routing through the gateway, and that bad packets get no answer. Then the
programs of the guest through its serial console (sh, mode "single"): ping
to this host and to 127.0.0.1, nc -u both ways, ifconfig down/up, route,
/proc/net/*; this script answers the guest's ARP and pings meanwhile.

Usage: test/net-test.py image [--device e1000|e1000e] [--smp N] [--fw uefi|bios]
"""
import argparse, os, socket, struct, subprocess, sys, time, glob, shutil

GUEST_IP = "10.0.2.15"
PEER_IP = "10.0.2.2"            # also the guest's default gateway
PEER_MAC = bytes.fromhex("525400aabbcc")
BCAST = b"\xff" * 6

def ip(s): return socket.inet_aton(s)

def csum(b):
    if len(b) % 2: b += b"\0"
    s = sum(struct.unpack("!%dH" % (len(b) // 2), b))
    while s >> 16: s = (s & 0xFFFF) + (s >> 16)
    return (~s) & 0xFFFF

def eth(dst, src, typ, payload): return dst + src + struct.pack("!H", typ) + payload

def arp(op, sha, spa, tha, tpa):
    return struct.pack("!HHBBH", 1, 0x0800, 6, 4, op) + sha + ip(spa) + tha + ip(tpa)

def ipv4(src, dst, proto, payload, frag=0, bad=False, ident=1):
    h = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), ident, frag, 64, proto, 0, ip(src), ip(dst))
    c = csum(h) ^ (0x1234 if bad else 0)
    return h[:10] + struct.pack("!H", c) + h[12:] + payload

def echo(ident, seq, data, bad=False):
    h = struct.pack("!BBHHH", 8, 0, 0, ident, seq) + data
    c = csum(h) ^ (0x0F0F if bad else 0)
    return h[:2] + struct.pack("!H", c) + h[4:]

class Wire:
    def __init__(self, port_peer, port_qemu):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(("127.0.0.1", port_peer))
        self.dst = ("127.0.0.1", port_qemu)
    def send(self, frame): self.s.sendto(frame, self.dst)
    def recv(self, timeout):
        self.s.settimeout(max(timeout, 0.001))
        try: return self.s.recv(4096)
        except socket.timeout: return None
    def expect(self, match, timeout):
        """First frame for which match(frame) is true (others are kept aside)"""
        end = time.time() + timeout
        while time.time() < end:
            f = self.recv(end - time.time())
            if f is None: break
            r = match(f)
            if r: return r
        return None

def parse_echo_reply(f, to_mac, to_ip):
    if len(f) < 42 or f[0:6] != to_mac or f[12:14] != b"\x08\x00": return None
    ihl = (f[14] & 0xF) * 4
    iph = f[14:14 + ihl]
    if iph[9] != 1 or iph[16:20] != ip(to_ip) or iph[12:16] != ip(GUEST_IP) or csum(iph) != 0: return None
    icmp = f[14 + ihl:14 + struct.unpack("!H", iph[2:4])[0]]
    if icmp[0] != 0 or csum(icmp) != 0: return None
    ident, seq = struct.unpack("!HH", icmp[4:8])
    return (ident, seq, icmp[8:])

def udp(src, dst, sport, dport, data):
    pseudo = ip(src) + ip(dst) + struct.pack("!BBH", 0, 17, 8 + len(data))
    h = struct.pack("!HHHH", sport, dport, 8 + len(data), 0)
    c = csum(pseudo + h + data) or 0xFFFF
    return h[:6] + struct.pack("!H", c) + data

def parse_ipv4(f):
    """(src, dst, proto, payload) of a good IPv4 frame, else None"""
    if len(f) < 34 or f[12:14] != b"\x08\x00": return None
    ihl = (f[14] & 0xF) * 4
    iph = f[14:14 + ihl]
    if csum(iph) != 0: return None
    tot = struct.unpack("!H", iph[2:4])[0]
    return (socket.inet_ntoa(iph[12:16]), socket.inet_ntoa(iph[16:20]), iph[9], f[14 + ihl:14 + tot])

TF_FIN, TF_SYN, TF_RST, TF_PSH, TF_ACK = 1, 2, 4, 8, 16

def tcp(src, dst, sport, dport, seq, ack, flags, wnd, data=b"", opts=b""):
    h = struct.pack("!HHIIBBHHH", sport, dport, seq & 0xFFFFFFFF, ack & 0xFFFFFFFF,
                    ((20 + len(opts)) // 4) << 4, flags, wnd, 0, 0) + opts
    pseudo = ip(src) + ip(dst) + struct.pack("!BBH", 0, 6, len(h) + len(data))
    return h[:16] + struct.pack("!H", csum(pseudo + h + data)) + h[18:] + data

def parse_tcp(src, dst, l4):
    """A good TCP segment as a dict, else None"""
    if len(l4) < 20 or csum(ip(src) + ip(dst) + struct.pack("!BBH", 0, 6, len(l4)) + l4) != 0: return None
    sport, dport, seq, ack, off, flags, wnd = struct.unpack("!HHIIBBH", l4[:16])
    hl = (off >> 4) * 4
    mss = None
    o = l4[20:hl]
    while o:
        if o[0] == 0: break
        if o[0] == 1: o = o[1:]; continue
        if len(o) < 2 or o[1] < 2: break
        if o[0] == 2 and o[1] == 4: mss = struct.unpack("!H", o[2:4])[0]
        o = o[o[1]:]
    return dict(sport=sport, dport=dport, seq=seq, ack=ack, flags=flags, wnd=wnd, data=l4[hl:], mss=mss)

def seq_lt(a, b): return ((a - b) & 0xFFFFFFFF) >= 0x80000000

class TcpSender:
    """This host connects to the guest and sends data: every 11th segment is
    lost, every 7th comes after the next one, every 13th twice. Go-back-N on
    3 duplicate ACKs or 0.5 s without progress."""
    def __init__(self, send, data, sport, dport):
        self.send, self.data, self.sport, self.dport = send, data, sport, dport
        self.iss = 0x7FFFFF00               # the sequence numbers wrap past 2^31
        self.una = self.nxt = self.iss + 1
        self.end = self.iss + 1 + len(data)  # FIN's sequence number
        self.state, self.wnd, self.mss, self.rcv_nxt = "syn", 0, 536, 0
        self.count, self.dup, self.held = 0, 0, None
        self.peer_fin = self.fin_acked = False
        self.last = 0
        self.syn()
    def out(self, seq, flags, data=b"", opts=b""):
        self.send(tcp(PEER_IP, GUEST_IP, self.sport, self.dport, seq, self.rcv_nxt, flags, 65535, data, opts))
    def syn(self):
        self.out(self.iss, TF_SYN, opts=b"\x02\x04\x05\xb4")
        self.last = time.time()
    def matches(self, t): return t["sport"] == self.dport and t["dport"] == self.sport
    def done(self): return self.fin_acked and self.peer_fin
    def pump(self):
        while self.state == "est" and seq_lt(self.nxt, self.end + 1) and seq_lt(self.nxt, self.una + max(self.wnd, 1)):
            if self.wnd == 0 and self.nxt != self.una: break
            n = min(self.mss, (self.end - self.nxt) & 0xFFFFFFFF, (self.una + max(self.wnd, 1) - self.nxt) & 0xFFFFFFFF)
            off = (self.nxt - self.iss - 1) & 0xFFFFFFFF
            fin = self.nxt + n == self.end
            seg = (self.nxt, TF_ACK | (TF_FIN if fin else 0), self.data[off:off + n])
            self.nxt = (self.nxt + n + (1 if fin else 0)) & 0xFFFFFFFF
            self.count += 1
            if self.count % 11 == 0: continue                   # lost
            if self.count % 7 == 0 and self.held is None:
                self.held = seg; continue                       # comes after the next one
            self.out(*seg)
            if self.count % 13 == 0: self.out(*seg)             # twice
            if self.held: self.out(*self.held); self.held = None
    def tick(self, now):
        if self.state == "syn" and now - self.last > 0.5: self.syn()
        elif self.state == "est" and not self.fin_acked and now - self.last > 0.5:
            if self.held: self.out(*self.held); self.held = None
            self.nxt, self.last = self.una, now
            self.pump()
    def on_seg(self, t):
        f = t["flags"]
        if f & TF_RST: self.state = "reset"; return
        if self.state == "syn":
            if f & TF_SYN and f & TF_ACK and t["ack"] == (self.iss + 1) & 0xFFFFFFFF:
                self.rcv_nxt = (t["seq"] + 1) & 0xFFFFFFFF
                self.mss, self.wnd, self.state = t["mss"] or 536, t["wnd"], "est"
                self.out(self.una, TF_ACK)
                self.last = time.time()
                self.pump()
            return
        if f & TF_ACK:
            if seq_lt(self.una, t["ack"]):
                self.una, self.dup, self.last = t["ack"], 0, time.time()
                if seq_lt(self.nxt, self.una): self.nxt = self.una
                if self.una == (self.end + 1) & 0xFFFFFFFF: self.fin_acked = True
            elif t["ack"] == self.una and not t["data"]:
                self.dup += 1
                if self.dup == 3: self.nxt = self.una
            self.wnd = t["wnd"]
        if f & TF_FIN and t["seq"] == self.rcv_nxt:
            self.rcv_nxt = (self.rcv_nxt + 1) & 0xFFFFFFFF
            self.peer_fin = True
            self.out(self.nxt, TF_ACK)
        self.pump()

class TcpReceiver:
    """The guest connects to this host and sends: the first copy of every 9th
    segment is lost, only in-order data is kept (others get a duplicate ACK),
    and after 60 KB the window is 0 for 1.5 s with no update from this side:
    the guest has to probe it. Then FIN both ways."""
    def __init__(self, send, port):
        self.send, self.port = send, port
        self.state, self.buf, self.count, self.seen = "listen", bytearray(), 0, set()
        self.zero_until, self.probes, self.fin = None, 0, False
        self.iss, self.peer, self.acked_fin = 900000, None, False
    def matches(self, t): return t["dport"] == self.port and (self.peer is None or t["sport"] == self.peer)
    def done(self): return self.acked_fin
    def wnd(self):
        return 0 if self.zero_until and time.time() < self.zero_until else 16384
    def out(self, seq, flags, opts=b""):
        self.send(tcp(PEER_IP, GUEST_IP, self.port, self.peer, seq, self.rcv_nxt, flags, self.wnd(), b"", opts))
    def tick(self, now): pass
    def on_seg(self, t):
        f = t["flags"]
        if f & TF_SYN:
            self.peer, self.rcv_nxt, self.state = t["sport"], (t["seq"] + 1) & 0xFFFFFFFF, "est"
            self.out(self.iss, TF_SYN | TF_ACK, b"\x02\x04\x05\xb4")
            return
        if self.state != "est": return
        if f & TF_ACK and t["ack"] == self.iss + 2 and self.fin: self.acked_fin = True
        d = t["data"]
        if self.zero_until and not d and (t["seq"] + 1) & 0xFFFFFFFF == self.rcv_nxt:
            self.probes += 1                                    # a zero window probe
        if self.zero_until and time.time() < self.zero_until:
            self.out(self.iss + 1 + (1 if self.fin else 0), TF_ACK)
            return
        if d:
            self.count += 1
            if self.count % 9 == 0 and t["seq"] not in self.seen:
                self.seen.add(t["seq"]); return                 # lost
            self.seen.add(t["seq"])
            if t["seq"] == self.rcv_nxt:
                self.buf += d
                self.rcv_nxt = (self.rcv_nxt + len(d)) & 0xFFFFFFFF
                if len(self.buf) >= 60 * 1024 and self.zero_until is None:
                    self.zero_until = time.time() + 1.5
        if f & TF_FIN and (t["seq"] + len(d)) & 0xFFFFFFFF == self.rcv_nxt and not self.fin:
            self.rcv_nxt = (self.rcv_nxt + 1) & 0xFFFFFFFF
            self.fin = True
            self.out(self.iss + 1, TF_ACK | TF_FIN)
            return
        if d or f & TF_FIN or self.fin or t["seq"] != self.rcv_nxt:     # not acceptable: ACK
            self.out(self.iss + 1 + (1 if self.fin else 0), TF_ACK)

def is_arp_request_for(f, target):
    return len(f) >= 42 and f[12:14] == b"\x08\x06" and f[20:22] == b"\x00\x01" and f[38:42] == ip(target)

failed = 0
def check(name, ok, extra=""):
    global failed
    print("net-test: %s: %s%s" % (name, "ok" if ok else "FAILED", (" (" + extra + ")") if extra else ""), flush=True)
    if not ok: failed += 1

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--device", default="e1000e")
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--fw", default="uefi")
    ap.add_argument("--timeout", type=int, default=240)
    a = ap.parse_args()

    base = 20000 + (os.getpid() % 2000) * 4
    p_peer, p_qemu, p_ser = base, base + 1, base + 2
    tag = "%s-%s-smp%d" % (a.device, a.fw, a.smp)
    log_path = "build/test-net-%s.log" % tag
    run_img = "build/test-net-run-%s.img" % tag
    shutil.copy(a.image, run_img)
    fw = []
    if a.fw == "uefi":
        code = (glob.glob("/usr/share/edk2/ovmf/OVMF_CODE.fd") + glob.glob("/usr/share/OVMF/OVMF_CODE_4M.fd") + glob.glob("/usr/share/OVMF/OVMF_CODE.fd"))[0]
        vars_ = (glob.glob("/usr/share/edk2/ovmf/OVMF_VARS.fd") + glob.glob("/usr/share/OVMF/OVMF_VARS_4M.fd") + glob.glob("/usr/share/OVMF/OVMF_VARS.fd"))[0]
        shutil.copy(vars_, "build/test-net-vars.fd")
        fw = ["-drive", "if=pflash,format=raw,readonly=on,file=" + code, "-drive", "if=pflash,format=raw,file=build/test-net-vars.fd"]

    wire = Wire(p_peer, p_qemu)
    ser_l = socket.socket(); ser_l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ser_l.bind(("127.0.0.1", p_ser)); ser_l.listen(1)
    qemu = os.environ.get("QEMU", "qemu-system-x86_64")
    cmd = [qemu, "-machine", "q35", "-device", "intel-iommu,aw-bits=48,caching-mode=on", "-m", "256", "-smp", str(a.smp), "-cpu", os.environ.get("QEMU_CPU", "max"),
           "-display", "none", "-no-reboot"] + fw + [
        "-drive", "file=%s,format=raw,if=none,id=disk" % run_img, "-device", "nvme,drive=disk,serial=TEST",
        "-netdev", "socket,id=n0,udp=127.0.0.1:%d,localaddr=127.0.0.1:%d" % (p_peer, p_qemu),
        "-device", "%s,netdev=n0,mac=52:54:00:12:34:56" % a.device,
        "-serial", "tcp:127.0.0.1:%d" % p_ser]
    q = subprocess.Popen(cmd)
    ser_l.settimeout(30)
    ser, _ = ser_l.accept()
    ser.setblocking(False)
    log = bytearray()
    def pump():
        try:
            while True:
                d = ser.recv(65536)
                if not d: break
                log.extend(d)
        except BlockingIOError: pass
    def wait_log(text, timeout):
        end = time.time() + timeout
        while time.time() < end:
            pump()
            if text.encode() in log: return True
            time.sleep(0.1)
        return False

    try:
        check("boot (net line in the kernel log)", wait_log("net: eth0", a.timeout))
        guest_mac = None
        # 1. ARP: who has 10.0.2.15? (repeated until the net thread runs)
        end = time.time() + a.timeout
        while time.time() < end and guest_mac is None:
            wire.send(eth(BCAST, PEER_MAC, 0x0806, arp(1, PEER_MAC, PEER_IP, b"\0" * 6, GUEST_IP)))
            guest_mac = wire.expect(lambda f: f[6:12] if len(f) >= 42 and f[12:14] == b"\x08\x06" and
                                    f[20:22] == b"\x00\x02" and f[28:32] == ip(GUEST_IP) and
                                    f[0:6] == PEER_MAC and f[32:38] == PEER_MAC else None, 1.0)
            pump()
        check("ARP reply", guest_mac == bytes.fromhex("525400123456"), guest_mac.hex() if guest_mac else "none")
        if guest_mac is None: return

        def ping(src_ip, src_mac, ident, seq, data=b"", bad_ip=False, bad_icmp=False, frag=0, reply_mac=None, timeout=2.0):
            wire.send(eth(guest_mac, src_mac, 0x0800, ipv4(src_ip, GUEST_IP, 1, echo(ident, seq, data, bad_icmp), frag, bad_ip)))
            if timeout == 0: return None
            return wire.expect(lambda f: parse_echo_reply(f, reply_mac or src_mac, src_ip), timeout)

        # 2. Ping from a known host
        payload = bytes(range(56))
        ok = 0
        for s in range(1, 6):
            r = ping(PEER_IP, PEER_MAC, 0x4242, s, payload)
            ok += r == (0x4242, s, payload)
        check("5 pings answered", ok == 5, "%d of 5" % ok)

        # 3. Unknown host: the reply waits for ARP, then goes (the flush)
        src2, mac2 = "10.0.2.99", bytes.fromhex("525400ddeeff")
        for s in range(3):
            wire.send(eth(guest_mac, mac2, 0x0800, ipv4(src2, GUEST_IP, 1, echo(7, s, b"queued"))))
        req = wire.expect(lambda f: f if is_arp_request_for(f, src2) else None, 3.0)
        check("ARP request for an unknown host", req is not None)
        time.sleep(0.3)
        wire.send(eth(guest_mac, mac2, 0x0806, arp(2, mac2, src2, guest_mac, GUEST_IP)))
        got = set()
        end = time.time() + 3
        while time.time() < end and len(got) < 3:
            r = wire.expect(lambda f: parse_echo_reply(f, mac2, src2), end - time.time())
            if r: got.add(r[1])
        check("queued replies sent after the ARP reply", got == {0, 1, 2}, "got seq %s" % sorted(got))

        # 4. Off the subnet: the reply goes to the gateway's MAC
        r = ping("192.0.2.7", PEER_MAC, 9, 1, b"route")
        check("reply through the gateway", r == (9, 1, b"route"))

        # 5. Bad packets: no answer
        check("bad IP checksum ignored", ping(PEER_IP, PEER_MAC, 1, 100, bad_ip=True, timeout=1.0) is None)
        check("bad ICMP checksum ignored", ping(PEER_IP, PEER_MAC, 1, 101, bad_icmp=True, timeout=1.0) is None)
        check("fragment ignored", ping(PEER_IP, PEER_MAC, 1, 102, frag=0x2000, timeout=1.0) is None)
        r = ping(PEER_IP, PEER_MAC, 1, 103, b"after")
        check("still answers after bad packets", r == (1, 103, b"after"))

        # 6. A burst bigger than the receive ring
        N = 200
        for s in range(N):
            ping(PEER_IP, PEER_MAC, 0x77, s, b"x" * 64, timeout=0)
            if s % 16 == 15: time.sleep(0.005)
        got = set()
        end = time.time() + 5
        while time.time() < end and len(got) < N:
            r = wire.expect(lambda f: parse_echo_reply(f, PEER_MAC, PEER_IP), end - time.time())
            if r and r[0] == 0x77: got.add(r[1])
        check("burst of %d pings" % N, len(got) >= N * 9 // 10, "%d answered" % len(got))

        # 7. The programs of the guest, through the shell on the serial console.
        # Meanwhile this host answers ARP and pings for PEER_IP and keeps the UDP it gets
        udp_got = []
        tcp_peers = []
        def tcp_send(seg):
            wire.send(eth(guest_mac, PEER_MAC, 0x0800, ipv4(PEER_IP, GUEST_IP, 6, seg)))
        def serve_frame(f):
            if is_arp_request_for(f, PEER_IP):
                wire.send(eth(f[6:12], PEER_MAC, 0x0806, arp(2, PEER_MAC, PEER_IP, f[22:28], socket.inet_ntoa(f[28:32]))))
                return
            pk = parse_ipv4(f)
            if pk is None or pk[1] != PEER_IP: return
            src, dst, proto, l4 = pk
            if proto == 1 and len(l4) >= 8 and l4[0] == 8 and csum(l4) == 0:
                rep = b"\0\0\0\0" + l4[4:]
                rep = rep[:2] + struct.pack("!H", csum(rep)) + rep[4:]
                wire.send(eth(f[6:12], PEER_MAC, 0x0800, ipv4(PEER_IP, src, 1, rep)))
            elif proto == 17 and len(l4) >= 8:
                pseudo = ip(src) + ip(dst) + struct.pack("!BBH", 0, 17, len(l4))
                sport, dport = struct.unpack("!HH", l4[:4])
                udp_got.append((sport, dport, l4[8:], csum(pseudo + l4) == 0))
            elif proto == 1:
                udp_got.append(("icmp", l4[0], l4[1], l4))
            elif proto == 6:
                t = parse_tcp(src, dst, l4)
                if t is None: return
                for peer in tcp_peers:
                    if peer.matches(t): peer.on_seg(t); return
                if not t["flags"] & TF_RST:     # nobody here: RST (connection refused)
                    tcp_send(tcp(PEER_IP, GUEST_IP, t["dport"], t["sport"], 0,
                                 t["seq"] + len(t["data"]) + (1 if t["flags"] & TF_SYN else 0), TF_RST | TF_ACK, 0))
        def serve(seconds):
            end = time.time() + seconds
            while time.time() < end:
                f = wire.recv(min(0.05, max(end - time.time(), 0.001)))
                if f: serve_frame(f)
                for peer in tcp_peers: peer.tick(time.time())
                pump()
        def sh(cmd, expect, timeout=15):
            """Runs cmd in the guest's shell; True when expect shows up after it"""
            serve(0.2)
            start = len(log)
            ser.setblocking(True)
            ser.sendall(cmd.encode() + b"\n")
            ser.setblocking(False)
            end = time.time() + timeout
            while time.time() < end:
                serve(0.1)
                if expect.encode() in log[start:]: return True
            return False

        sh("", " $ ", 5)
        check("ifconfig eth0", sh("ifconfig eth0", "inet 10.0.2.15") and wait_log("netmask 255.255.255.0", 3) and
              wait_log("ether 52:54:00:12:34:56", 3))
        check("route: default via 10.0.2.2", sh("route", "0.0.0.0         10.0.2.2        0.0.0.0         UG"))
        check("guest pings this host (ping program)", sh("ping -c 3 -i 0.2 10.0.2.2", "3 packets transmitted, 3 received"))
        check("guest pings 127.0.0.1 (loopback)", sh("ping -c 2 -i 0.2 127.0.0.1", "2 packets transmitted, 2 received"))
        check("ping of a host that does not answer: 100% loss",
              sh("ping -c 2 -i 0.2 -W 1 10.0.2.77", "2 packets transmitted, 0 received", 20))

        # UDP guest -> host
        del udp_got[:]
        sh("echo hello-from-guest | nc -u 10.0.2.2 5555", " $ ", 10)
        serve(0.5)
        u = [x for x in udp_got if x[1] == 5555]
        check("UDP guest -> host (nc -u)", u and u[0][2] == b"hello-from-guest\n" and u[0][3],
              repr(u[:1]))
        # UDP host -> guest: nc -u -l prints it, its reply comes back to our port
        start = len(log)
        ser.setblocking(True)
        ser.sendall(b"nc -u -l -w 3 6000\n")
        ser.setblocking(False)
        serve(1.5)
        wire.send(eth(guest_mac, PEER_MAC, 0x0800, ipv4(PEER_IP, GUEST_IP, 17, udp(PEER_IP, GUEST_IP, 40000, 6000, b"hello-from-host\n"))))
        serve(1.0)
        check("UDP host -> guest (nc -u -l)", b"hello-from-host" in log[start:])
        serve(3.5)
        # A closed port: ICMP port unreachable
        del udp_got[:]
        wire.send(eth(guest_mac, PEER_MAC, 0x0800, ipv4(PEER_IP, GUEST_IP, 17, udp(PEER_IP, GUEST_IP, 40001, 7, b"anyone?"))))
        serve(1.0)
        check("UDP to a closed port: ICMP port unreachable", any(x[0] == "icmp" and x[1] == 3 and x[2] == 3 for x in udp_got))

        # TCP host -> guest through a lossy wire: the guest keeps it in /tmp/rx
        data = os.urandom(256 * 1024)
        start = len(log)
        ser.setblocking(True)
        ser.sendall(b"nc -l 7001 > /tmp/rx\n")
        ser.setblocking(False)
        serve(1.5)
        tx = TcpSender(tcp_send, data, 41000, 7001)
        tcp_peers.append(tx)
        end = time.time() + 90
        t0 = time.time()
        while time.time() < end and not tx.done(): serve(0.2)
        print("net-test: host -> guest took %.1f s" % (time.time() - t0), flush=True)
        check("TCP host -> guest: 256 KB with loss, reordering, duplicates", tx.done(),
              "state %s, acked %d of %d" % (tx.state, (tx.una - tx.iss - 1) & 0xFFFFFFFF, len(data)))
        serve(0.5)
        check("TCP: guest got all of it", sh("wc /tmp/rx", " %d /tmp/rx" % len(data), 10))
        # TCP guest -> host: the same bytes back, through loss and a zero window
        rx = TcpReceiver(tcp_send, 7002)
        tcp_peers.append(rx)
        t0 = time.time()
        sh("nc 10.0.2.2 7002 < /tmp/rx", " $ ", 90)
        print("net-test: guest -> host took %.1f s" % (time.time() - t0), flush=True)
        end = time.time() + 10
        while time.time() < end and not rx.done(): serve(0.2)
        check("TCP guest -> host: same 256 KB back (loss, zero window), FIN both ways",
              bytes(rx.buf) == data and rx.done(), "%d bytes, equal %s, fin %s" % (len(rx.buf), bytes(rx.buf) == data, rx.done()))
        check("TCP: the guest probed the zero window", rx.probes > 0, "%d probes" % rx.probes)
        check("TCP: connect to a closed port is refused", sh("nc 10.0.2.2 7003", "Connection refused", 10))
        sh("cat /proc/net/tcp", "Tcp: ActiveOpens", 5)
        del tcp_peers[:]

        check("/proc/net/arp", sh("cat /proc/net/arp", "10.0.2.99"))
        # Interface down: no answers (and the neighbours are forgotten); up again: answers
        sh("ifconfig eth0 down", " $ ", 5)
        r = ping(PEER_IP, PEER_MAC, 0x99, 1, b"down", timeout=1.0)
        check("ifconfig eth0 down: no answer", r is None)
        sh("ifconfig eth0 up", " $ ", 5)
        # The guest forgot our MAC: the reply waits for its ARP request, which serve() answers
        del udp_got[:]
        ping(PEER_IP, PEER_MAC, 0x99, 2, b"up", timeout=0)
        serve(2.0)
        check("ifconfig eth0 up: answers again (after ARP)",
              any(x[0] == "icmp" and x[1] == 0 and x[3][8:] == b"up" for x in udp_got))
        check("route add -net", sh("route add -net 198.51.100.0/24 gw 10.0.2.2 dev eth0", " $ ", 5) and
              sh("cat /proc/net/route", "eth0\t006433C6\t0202000A\t0003"))

        # /proc/net
        check("/proc/net/dev", sh("cat /proc/net/dev", "eth0:"))
        check("/proc/net/snmp", sh("cat /proc/net/snmp", "Udp: InDatagrams"))
        check("diag drivers: the card", sh("diag drivers e1000", "eth0"))
        check("/proc/net/udp header", sh("cat /proc/net/udp", "local_address"))
        pump()
        bad = [l for l in log.decode(errors="replace").splitlines() if "BUG:" in l or "PANIC" in l or "panic" in l.lower()]
        check("no kernel BUG/panic", not bad, "; ".join(bad[:3]))
    finally:
        pump()
        q.kill()
        q.wait()
        with open(log_path, "wb") as f: f.write(log)
        print("net-test (%s): %s (log %s)" % (tag, "passed" if failed == 0 else "%d FAILED" % failed, log_path), flush=True)
    sys.exit(1 if failed else 0)

main()
