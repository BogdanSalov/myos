#!/usr/bin/env python3
"""
make test-usb (part): USB mice on QEMU's xHCI (qemu-xhci + usb-mouse + usb-tablet).

The guest boots in mode "single" (sh on the serial console) with a usb-mouse
and a usb-tablet plugged in. QMP (input-send-event) moves them while evtest
reads the mouse input device in the guest (evtest): relative motion, buttons, the wheel;
absolute positions of the tablet move the kernel's pointer to that point.
Then the mouse is pulled out (a held button is released) and plugged in again,
and 700 reports make the interrupt endpoint's ring wrap around.

Usage: tests/usb-hid-test.py [--cmdline "extra kernel words"] [--smp N] [--tag name]
"""
import argparse, glob, json, os, re, shutil, socket, subprocess, sys, time

failures = 0

def check(name, ok, detail=""):
    global failures
    print("%s: %s%s" % ("ok  " if ok else "FAIL", name, (" (%s)" % (detail,)) if detail != "" else ""))
    if not ok:
        failures += 1

class Qmp:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(path)
        self.f = self.s.makefile("rwb", buffering=0)
        self._read()                        # greeting
        self.cmd("qmp_capabilities")

    def _read(self):
        while True:
            line = self.f.readline()
            if not line:
                raise RuntimeError("QMP closed")
            msg = json.loads(line)
            if "event" not in msg:
                return msg

    def cmd(self, name, **args):
        req = {"execute": name}
        if args:
            req["arguments"] = args
        self.f.write(json.dumps(req).encode() + b"\n")
        r = self._read()
        if "error" in r:
            raise RuntimeError("%s: %s" % (name, r["error"]))
        return r.get("return")

    def hmp(self, line):
        return self.cmd("human-monitor-command", **{"command-line": line})

    def send(self, *events):
        self.cmd("input-send-event", events=list(events))

def rel(axis, v):
    return {"type": "rel", "data": {"axis": axis, "value": v}}

def absolute(axis, v):
    return {"type": "abs", "data": {"axis": axis, "value": v}}

def btn(name, down):
    return {"type": "btn", "data": {"button": name, "down": down}}

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cmdline", default="")
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--tag", default="msix")
    ap.add_argument("--timeout", type=int, default=120)
    ap.add_argument("--usb1", action="store_true", help="full speed devices (usb_version=1)")
    a = ap.parse_args()
    os.makedirs("build", exist_ok=True)

    cfg = "build/grub-hidtest-%s.cfg" % a.tag
    with open(cfg, "w") as f:
        f.write("set default=0\nset timeout=0\ninsmod all_video\n"
                "menuentry \"MyOS USB HID test\" {\n    multiboot2 /boot/kernel.bin single %s\n"
                "    set gfxpayload=1024x768x32,1024x768,auto\n    boot\n}\n" % a.cmdline)
    img = "build/test-hid-%s.img" % a.tag
    subprocess.run(["bash", "make-disk.sh", img], env=dict(os.environ, GRUB_CFG=cfg), stdout=subprocess.DEVNULL,
                   check=True)

    code = (glob.glob("/usr/share/edk2/ovmf/OVMF_CODE.fd") + glob.glob("/usr/share/OVMF/OVMF_CODE_4M.fd") +
            glob.glob("/usr/share/OVMF/OVMF_CODE.fd"))[0]
    vars_ = (glob.glob("/usr/share/edk2/ovmf/OVMF_VARS.fd") + glob.glob("/usr/share/OVMF/OVMF_VARS_4M.fd") +
             glob.glob("/usr/share/OVMF/OVMF_VARS.fd"))[0]
    vars_run = "build/test-hid-vars-%s.fd" % a.tag
    shutil.copy(vars_, vars_run)

    port = 23000 + (os.getpid() % 2000) * 2
    qmp_path = "build/hid-qmp-%s.sock" % a.tag
    if os.path.exists(qmp_path):
        os.remove(qmp_path)
    ser_l = socket.socket()
    ser_l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ser_l.bind(("127.0.0.1", port))
    ser_l.listen(1)
    qemu = os.environ.get("QEMU", "qemu-system-x86_64")
    speed = ",usb_version=1" if a.usb1 else ""
    cmd = [qemu, "-m", "256", "-smp", str(a.smp), "-display", "none", "-no-reboot",
           "-drive", "if=pflash,format=raw,readonly=on,file=" + code, "-drive", "if=pflash,format=raw,file=" + vars_run,
           "-drive", "file=%s,format=raw" % img,
           "-device", "qemu-xhci,id=xhci",
           "-device", "usb-mouse,bus=xhci.0,id=m1" + speed,
           "-device", "usb-tablet,bus=xhci.0,id=t1" + speed,
           "-qmp", "unix:%s,server,nowait" % qmp_path,
           "-serial", "tcp:127.0.0.1:%d" % port]
    q = subprocess.Popen(cmd)
    proto = "boot" if "usbhid=boot" in a.cmdline else "report"
    ser_l.settimeout(30)
    ser, _ = ser_l.accept()
    ser.setblocking(False)
    log = bytearray()
    log_path = "build/test-hid-%s.log" % a.tag

    def pump():
        try:
            while True:
                d = ser.recv(65536)
                if not d:
                    break
                log.extend(d)
        except BlockingIOError:
            pass

    def wait_log(text, timeout, start=0):
        end = time.time() + timeout
        while time.time() < end:
            pump()
            if text.encode() in log[start:]:
                return True
            time.sleep(0.1)
        return False

    def sh(command, timeout=20, during=None):
        """Runs a shell command, returns its output (up to the end marker).
        during(): called once the command runs (events for evtest)"""
        start = len(log)
        ser.setblocking(True)
        ser.sendall(command.encode() + b"\n")
        ser.setblocking(False)
        if during:
            wait_log("Waiting for events", 10, start)
            time.sleep(0.3)
            during()
        ser.setblocking(True)
        ser.sendall(b"echo @@DO''NE@@\n")
        ser.setblocking(False)
        wait_log("@@DONE@@", timeout, start)
        out = log[start:].decode(errors="replace")
        return out.split("@@DONE@@")[0]

    def pointer():
        out = sh("evtest -i mouse")
        m = re.search(r"pointer at (-?\d+),(-?\d+), buttons 0x([0-9a-f]+)", out)
        return (int(m.group(1)), int(m.group(2)), int(m.group(3), 16)) if m else None

    try:
        check("boot to the shell", wait_log("init: starting", a.timeout) and wait_log("\n", 5))
        time.sleep(2)
        pump()
        text = log.decode(errors="replace")
        check("usb-mouse found at boot", re.search(r"usb-hid: \S+: mouse \(%s protocol, \d buttons, wheel" % proto, text)
              is not None)
        check("devices at the expected speed", ("full speed" if a.usb1 else "high speed") in text)
        check("usb-tablet found at boot", re.search(r"usb-hid: \S+: absolute pointer \(report protocol", text)
              is not None)
        out = sh("cat /proc/usb")
        check("/proc/usb: driver usb-hid", out.count("driver: usb-hid") == 2, out.count("driver: usb-hid"))
        out = sh("evtest -i mouse")
        check("the mouse has a wheel", ", wheel" in out)

        qmp = Qmp(qmp_path)
        mice = qmp.hmp("info mice")
        m = re.search(r"Mouse #(\d+): QEMU HID Mouse", mice) or re.search(r"Mouse #(\d+): QEMU USB Mouse", mice)
        check("QEMU lists the USB mouse", m is not None, mice.strip().replace("\n", "; "))
        if m:
            qmp.hmp("mouse_set %s" % m.group(1))

        # Relative motion and buttons
        out = sh("evtest -n 4 mouse", 20, lambda: (qmp.send(rel("x", 10), rel("y", 5)),
                                                    time.sleep(0.2),
                                                    qmp.send(btn("left", True)), time.sleep(0.2),
                                                    qmp.send(btn("left", False))))
        check("motion: REL X 10", "REL 0 X value 10" in out, out.strip()[-300:])
        check("motion: REL Y 5", "REL 1 Y value 5" in out)
        check("left button pressed and released", "BTN_LEFT value 1" in out and "BTN_LEFT value 0" in out)

        out = sh("evtest -n 4 mouse", 20, lambda: (qmp.send(btn("right", True)), time.sleep(0.2),
                                                    qmp.send(btn("right", False)), time.sleep(0.2),
                                                    qmp.send(btn("middle", True)), time.sleep(0.2),
                                                    qmp.send(btn("middle", False))))
        check("right and middle buttons", "BTN_RIGHT value 1" in out and "BTN_MIDDLE value 0" in out,
              out.strip()[-300:])

        out = sh("evtest -n 2 mouse", 20, lambda: (qmp.send(btn("wheel-up", True)), time.sleep(0.05),
                                                    qmp.send(btn("wheel-up", False)), time.sleep(0.2),
                                                    qmp.send(btn("wheel-down", True)), time.sleep(0.05),
                                                    qmp.send(btn("wheel-down", False))))
        check("wheel: up = 1, down = -1", "WHEEL value 1" in out and "WHEEL value -1" in out, out.strip()[-300:])

        # Negative and large motion (more than one report's worth)
        out = sh("evtest -n 2 mouse", 20, lambda: qmp.send(rel("x", -7), rel("y", -3)))
        check("negative motion", "X value -7" in out and "Y value -3" in out, out.strip()[-300:])

        # Tablet: absolute positions (0..32767) are points of the 1024x768 screen
        qmp.send(absolute("x", 16384), absolute("y", 16384))
        time.sleep(0.5)
        p = pointer()
        check("tablet moves the pointer to the middle", p is not None and abs(p[0] - 511) <= 1 and abs(p[1] - 383) <= 1,
              p)
        qmp.send(absolute("x", 32767), absolute("y", 0))
        time.sleep(0.5)
        p = pointer()
        check("tablet: top right corner", p is not None and p[0] == 1023 and p[1] == 0, p)
        out = sh("evtest -n 1 mouse", 20, lambda: qmp.send(absolute("x", 32767 - 32), absolute("y", 0)))
        check("tablet: motion events", re.search(r"REL 0 X value -1\b", out) is not None, out.strip()[-300:])

        # Hotplug: the mouse pulled out with the left button held, then plugged in again
        if m:
            qmp.hmp("mouse_set %s" % m.group(1))
        qmp.send(btn("left", True))
        time.sleep(0.5)
        p = pointer()
        check("button held", p is not None and p[2] & 1, p)
        start = len(log)
        qmp.cmd("device_del", id="m1")
        check("mouse pulled out", wait_log("disconnected", 20, start))
        time.sleep(0.5)
        p = pointer()
        check("its held button released", p is not None and p[2] == 0, p)
        start = len(log)
        qmp.cmd("device_add", driver="usb-mouse", bus="xhci.0", id="m2", **({"usb_version": 1} if a.usb1 else {}))
        check("plugged in again", wait_log("usb-hid:", 20, start) and wait_log("mouse (%s protocol" % proto, 5, start))
        time.sleep(1)
        mice = qmp.hmp("info mice")
        ids = re.findall(r"Mouse #(\d+): (QEMU HID Mouse|QEMU USB Mouse)", mice)
        if ids:
            qmp.hmp("mouse_set %s" % ids[-1][0])
        out = sh("evtest -n 2 mouse", 20, lambda: qmp.send(rel("x", 3), rel("y", 4)))
        check("the new mouse works", "X value 3" in out and "Y value 4" in out, out.strip()[-300:])

        # Many reports: the interrupt endpoint's ring wraps around (255 TRBs) several times
        p0 = pointer()
        for i in range(700):
            qmp.send(rel("y", 1))
            time.sleep(0.004)
        time.sleep(0.5)
        p1 = pointer()
        check("700 reports: the pointer moved 700 down", p0 is not None and p1 is not None and
              p1[1] == min(767, p0[1] + 700), (p0, p1))

        start = len(log)
        ser.setblocking(True)
        ser.sendall(b"halt\n")
        ser.setblocking(False)
        wait_log("init: power off", 30, start)
        try:
            q.wait(30)
        except subprocess.TimeoutExpired:
            pass
        pump()
    finally:
        if q.poll() is None:
            q.kill()
            q.wait()
        with open(log_path, "wb") as f:
            f.write(log)

    check("no kernel BUG or panic", b"BUG:" not in log and b"PANIC" not in log and b"panic" not in log)
    print("usb hid test (%s): %s (log: %s)" % (a.tag, "passed" if failures == 0 else "%d FAILED" % failures, log_path))
    sys.exit(1 if failures else 0)

if __name__ == "__main__":
    main()
