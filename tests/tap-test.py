#!/usr/bin/env python3
"""
make test-tap: MyOS on a real Linux tap interface, against the host's own
network stack (not an emulated peer like tests/net-test.py). Needs the tap up
with the host address (see the tap comment in the Makefile):
    ip tuntap add dev tap0 mode tap user $USER
    ip addr add 192.168.56.1/24 dev tap0 && ip link set tap0 up

Checks: the host pings the guest (Linux ping, also 1400 byte packets), the
guest pings the host (MyOS ping), UDP guest -> host (nc -u, a Python socket
here), UDP host -> guest (nc -u -l), and the host's ARP entry for the guest.

Usage: tests/tap-test.py image [--tap tap0] [--device e1000e|e1000]
       [--guest 192.168.56.2] [--host 192.168.56.1]
"""
import argparse, glob, os, socket, subprocess, sys, time, shutil

failed = 0
def check(name, ok, extra=""):
    global failed
    print("tap-test: %s: %s%s" % (name, "ok" if ok else "FAILED", (" (" + extra + ")") if extra else ""), flush=True)
    if not ok: failed += 1

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--tap", default="tap0")
    ap.add_argument("--device", default="e1000e")
    ap.add_argument("--guest", default="192.168.56.2")
    ap.add_argument("--host", default="192.168.56.1")
    ap.add_argument("--fw", default="uefi")
    ap.add_argument("--timeout", type=int, default=240)
    a = ap.parse_args()
    if not os.path.exists("/sys/class/net/%s" % a.tap):
        print("tap-test: no interface %s (see the comment at the top)" % a.tap)
        sys.exit(2)

    p_ser = 21000 + os.getpid() % 2000
    log_path = "build/test-tap-%s.log" % a.device
    run_img = "build/test-tap-run.img"
    shutil.copy(a.image, run_img)
    ser_l = socket.socket(); ser_l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ser_l.bind(("127.0.0.1", p_ser)); ser_l.listen(1)
    qemu = os.environ.get("QEMU", "qemu-system-x86_64")
    fw = []
    if a.fw == "uefi":
        code = (glob.glob("/usr/share/edk2/ovmf/OVMF_CODE.fd") + glob.glob("/usr/share/OVMF/OVMF_CODE_4M.fd") + glob.glob("/usr/share/OVMF/OVMF_CODE.fd"))[0]
        vars_ = (glob.glob("/usr/share/edk2/ovmf/OVMF_VARS.fd") + glob.glob("/usr/share/OVMF/OVMF_VARS_4M.fd") + glob.glob("/usr/share/OVMF/OVMF_VARS.fd"))[0]
        shutil.copy(vars_, "build/test-tap-vars.fd")
        fw = ["-drive", "if=pflash,format=raw,readonly=on,file=" + code, "-drive", "if=pflash,format=raw,file=build/test-tap-vars.fd"]
    cmd = [qemu, "-m", "256", "-display", "none", "-no-reboot"] + fw + ["-drive", "file=%s,format=raw" % run_img,
           "-netdev", "tap,id=n0,ifname=%s,script=no,downscript=no" % a.tap,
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
    def wait_for(text, start, timeout):
        end = time.time() + timeout
        while time.time() < end:
            pump()
            if text.encode() in log[start:]: return True
            time.sleep(0.05)
        return False
    def sh(cmdline, expect, timeout=15):
        start = len(log)
        ser.setblocking(True)
        ser.sendall(cmdline.encode() + b"\n")
        ser.setblocking(False)
        return wait_for(expect, start, timeout)
    def host_ping(args):
        r = subprocess.run(["ping", "-n"] + args + [a.guest], capture_output=True, text=True, timeout=60)
        return r.returncode == 0, (r.stdout.strip().splitlines() or [""])[-1]

    try:
        check("boot (eth0 configured from ip=)", wait_for("net: eth0 %s/24" % a.guest, 0, a.timeout))
        check("shell", sh("", " $ ", 20))
        ok, last = host_ping(["-c", "5", "-i", "0.2", "-W", "2"])
        check("host pings the guest", ok, last)
        ok, last = host_ping(["-c", "3", "-i", "0.2", "-W", "2", "-s", "1400"])
        check("host pings the guest, 1400 bytes", ok, last)
        neigh = subprocess.run(["ip", "neigh", "show", a.guest, "dev", a.tap], capture_output=True, text=True).stdout
        check("the host's ARP entry for the guest", "52:54:00:12:34:56" in neigh, neigh.strip())
        check("guest pings the host", sh("ping -c 3 -i 0.2 %s" % a.host, "3 packets transmitted, 3 received"))
        check("guest pings the host, 1400 bytes", sh("ping -c 2 -i 0.2 -s 1400 %s" % a.host, "2 packets transmitted, 2 received"))

        # UDP guest -> host
        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        u.bind((a.host, 5555))
        u.settimeout(10)
        sh("echo hello-from-myos | nc -u %s 5555" % a.host, " $ ", 10)
        try: data, frm = u.recvfrom(2048)
        except socket.timeout: data, frm = b"", None
        check("UDP guest -> host", data == b"hello-from-myos\n" and frm and frm[0] == a.guest, repr((data, frm)))
        # UDP host -> guest, and the guest's reply on the same socket (nc sends stdin to the first sender)
        start = len(log)
        ser.setblocking(True)
        ser.sendall(b"nc -u -l -w 3 6000\n")
        ser.setblocking(False)
        time.sleep(1.5)
        u.sendto(b"hello-from-linux\n", (a.guest, 6000))
        check("UDP host -> guest", wait_for("hello-from-linux", start, 5))
        wait_for(" $ ", start + 1, 8)
        # A closed port: Linux gets ICMP port unreachable (ECONNREFUSED on a connected socket)
        c = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        c.connect((a.guest, 7))
        c.settimeout(3)
        c.send(b"anyone?")
        try: c.recv(100); refused = False
        except ConnectionRefusedError: refused = True
        except socket.timeout: refused = False
        check("UDP to a closed port of the guest: ECONNREFUSED on the host", refused)

        sh("cat /proc/net/arp", " $ ", 5)
        sh("cat /proc/net/nic", " $ ", 5)
        pump()
        bad = [l for l in log.decode(errors="replace").splitlines() if "BUG:" in l or "PANIC" in l or "panic" in l.lower()]
        check("no kernel BUG/panic", not bad, "; ".join(bad[:3]))
    finally:
        pump()
        q.kill()
        q.wait()
        with open(log_path, "wb") as f: f.write(log)
        print("tap-test (%s on %s): %s (log %s)" % (a.device, a.tap, "passed" if failed == 0 else "%d FAILED" % failed, log_path), flush=True)
    sys.exit(1 if failed else 0)

main()
