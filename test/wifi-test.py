#!/usr/bin/env python3
"""
Wi-Fi management test: boots a copy of the image in QEMU with the simulated
Wi-Fi card (kernel parameter "wifisim", kernel/drivers/net/wifisim.c) and
drives netd from the guest's shell while access points come and go:

  - join with a wrong and with the right passphrase; later without one
  - no answers behind the access point -> no internet; answers -> internet
  - the access point disappears -> connection and address are dropped;
    it comes back -> netd joins it by itself
  - disconnected by hand -> netd stays away from it

  make && test/wifi-test.py build/myos.img
"""

import argparse, glob, os, shutil, socket, subprocess, sys, tempfile, time

ESP, ROOT = 2048 * 512, 133120 * 512        # the partitions of tools/make-disk.sh
SSID, PASS = "Home", "correct-horse"
failed = 0

def check(name, ok, extra=""):
    global failed
    print("wifi-test: %s: %s%s" % (name, "ok" if ok else "FAILED", " (%s)" % extra if extra else ""), flush=True)
    failed += not ok

def listen(port):
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", port))
    s.listen(16)
    return s

def firmware(kind):
    return (glob.glob("/usr/share/edk2/ovmf/OVMF_%s.fd" % kind) + glob.glob("/usr/share/OVMF/OVMF_%s_4M.fd" % kind) +
            glob.glob("/usr/share/OVMF/OVMF_%s.fd" % kind))[0]

class Guest:
    def __init__(self, image, tmp, online_port, serial_port):
        img = tmp + "/disk.img"
        shutil.copy(image, img)
        shutil.copy(firmware("VARS"), tmp + "/vars.fd")
        cfg = subprocess.run(["mtype", "-i", "%s@@%d" % (img, ESP), "::/EFI/MyOS/BOOT.CFG"],
                             check=True, capture_output=True, text=True).stdout
        self.put(img, tmp, ESP, "/EFI/MyOS/BOOT.CFG", cfg.strip() + " ip=dhcp wifisim single")
        self.put(img, tmp, ROOT, "/config/netd/online.cfg", "check 10.0.2.2 %d\n" % online_port)
        listener = listen(serial_port)
        self.log = bytearray()
        self.qemu = subprocess.Popen(
            [os.environ.get("QEMU", "qemu-system-x86_64"), "-machine", "q35", "-device", "intel-iommu,aw-bits=48,caching-mode=on", "-m", "256", "-cpu", os.environ.get("QEMU_CPU", "max"),
             "-display", "none", "-no-reboot",
             "-drive", "if=pflash,format=raw,readonly=on,file=" + firmware("CODE"),
             "-drive", "if=pflash,format=raw,file=%s/vars.fd" % tmp,
             "-drive", "file=%s,format=raw,if=none,id=disk" % img, "-device", "nvme,drive=disk,serial=TEST",
             "-netdev", "user,id=n0", "-device", "e1000e,netdev=n0",
             "-serial", "tcp:127.0.0.1:%d" % serial_port])
        listener.settimeout(30)
        self.serial, _ = listener.accept()
        self.serial.settimeout(0.1)

    @staticmethod
    def put(img, tmp, offset, path, text):
        with open(tmp + "/file", "w") as f:
            f.write(text)
        subprocess.run(["mcopy", "-o", "-i", "%s@@%d" % (img, offset), tmp + "/file", "::" + path], check=True)

    def read_until(self, done, timeout):
        end = time.time() + timeout
        while time.time() < end:
            try:
                self.log.extend(self.serial.recv(65536))
            except socket.timeout:
                pass
            if done():
                return True
        return False

    def sh(self, command, timeout=60):
        """The output of command in the guest's shell"""
        start = len(self.log)
        self.serial.sendall(command.encode() + b"\n")
        self.read_until(lambda: self.log[start:].count(b"\n") and self.log[start:].rstrip().endswith(b"$"), timeout)
        return self.log[start:].decode(errors="replace")

    def wait(self, command, words, timeout):
        """Runs command until its output has every word: seconds it took, or None"""
        begin = time.time()
        while time.time() - begin < timeout:
            out = self.sh(command)
            if all(w in out for w in words):
                return time.time() - begin
            time.sleep(0.5)
        return None

    def expect(self, name, command, words, timeout):
        took = self.wait(command, words, timeout)
        check(name, took is not None, "" if took is None else "%.1f s" % took)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--timeout", type=int, default=120, help="for the boot")
    a = ap.parse_args()
    base = 24000 + os.getpid() % 5000 * 2
    server = listen(base)
    with tempfile.TemporaryDirectory(prefix="wifi-test-") as tmp:
        g = Guest(a.image, tmp, base, base + 1)
        try:
            booted = g.read_until(lambda: b" $ " in g.log, a.timeout)
            check("boot to the shell", booted)
            if not booted:
                return 1
            appear = 'echo "ap %s %s" > /dev/wifisim' % (SSID, PASS)
            g.sh(appear)
            check("scan", '"%s"' % SSID in g.sh("wifi scan"))
            check("wrong passphrase", "check the password" in g.sh("wifi connect %s wrong-pass" % SSID))
            check("right passphrase", "IPv4 address: 10.0.2." in g.sh("wifi connect %s %s" % (SSID, PASS)))
            g.expect("internet behind it", "ifconfig wlan0", ["internet yes"], 10)

            server.close()
            g.sh("ping -c 1 10.0.2.77")     # nobody has this address: traffic without an answer
            g.expect("no internet noticed", "ifconfig wlan0", ["internet no"], 20)
            server = listen(base)
            g.expect("internet is back", "ifconfig wlan0", ["internet yes"], 40)

            g.sh('echo "gone %s" > /dev/wifisim' % SSID)
            g.expect("lost access point noticed", "wifi status", ["was lost"], 10)
            check("its address is dropped", "inet 10.0.2." not in g.sh("ifconfig wlan0"))
            g.sh(appear)
            g.expect("joined again by itself", "wifi status", ["Wi-Fi: Connected", "automatically", "IPv4: 10.0.2."], 60)

            g.sh("wifi disconnect")
            time.sleep(8)
            check("stays disconnected by hand", "Wi-Fi: Disconnected" in g.sh("wifi status"))
            check("saved passphrase", "IPv4 address: 10.0.2." in g.sh("wifi connect %s" % SSID))
            check("no kernel BUG/panic", b"BUG:" not in g.log and b"PANIC" not in g.log)
        finally:
            g.qemu.kill()
            with open("build/wifi-test.log", "wb") as f:
                f.write(g.log)
    print("wifi-test: %s (log build/wifi-test.log)" % ("passed" if failed == 0 else "%d FAILED" % failed))
    return 1 if failed else 0

sys.exit(main())
