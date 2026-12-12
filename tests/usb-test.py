#!/usr/bin/env python3
"""
make test-usb: USB flash drives on QEMU's xHCI (qemu-xhci + usb-storage).

The guest boots in mode "single" (sh on the serial console) with one drive
plugged in (GPT, FAT32, HELLO.TXT). Through the shell: /proc/usb, /proc/disks,
reading the drive, writing a small and a big file. Through the QEMU monitor:
a second drive (MBR, FAT16) plugged in, read, pulled out (unmounted), plugged
in again. After power off the host reads the files the guest wrote.

Usage: tests/usb-test.py [--cmdline "extra kernel words"] [--smp N] [--tag name]
(the image is built here: make-disk.sh with a GRUB config for mode single)
"""
import argparse, glob, os, re, shutil, socket, subprocess, sys, time

failures = 0

def check(name, ok, detail=""):
    global failures
    print("%s: %s%s" % ("ok  " if ok else "FAIL", name, (" (%s)" % detail) if detail else ""))
    if not ok:
        failures += 1

def run(cmd, **kw):
    subprocess.run(cmd, check=True, **kw)

def make_stick(path, label, scheme, fat, files):
    """A drive image: one FAT partition at 1 MiB (scheme gpt or dos)"""
    size_mb = 64
    if os.path.exists(path):
        os.remove(path)
    with open(path, "wb") as f:
        f.truncate(size_mb << 20)
    if scheme == "gpt":
        table = "label: gpt\nstart=2048, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7\n"
    else:
        table = "label: dos\nstart=2048, type=%s\n" % ("c" if fat == 32 else "6")
    run(["sfdisk", "-q", path], input=table.encode())
    run(["mkfs.fat", "-F", str(fat), "-n", label, "--offset", "2048", path, str((size_mb - 2) * 1024)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for name, data in files.items():
        tmp = "build/usb-file.tmp"
        with open(tmp, "wb") as f:
            f.write(data)
        run(["mcopy", "-i", path + "@@1M", tmp, "::" + name])
        os.remove(tmp)

def read_file(img, name):
    r = subprocess.run(["mtype", "-i", img + "@@1M", "::" + name], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    return r.stdout if r.returncode == 0 else None

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cmdline", default="")
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--tag", default="msix")
    ap.add_argument("--timeout", type=int, default=120)
    a = ap.parse_args()
    os.makedirs("build", exist_ok=True)

    cfg = "build/grub-usbtest-%s.cfg" % a.tag
    with open(cfg, "w") as f:
        f.write("set default=0\nset timeout=0\ninsmod all_video\n"
                "menuentry \"MyOS USB test\" {\n    multiboot2 /boot/kernel.bin single %s\n"
                "    set gfxpayload=1024x768x32,1024x768,auto\n    boot\n}\n" % a.cmdline)
    img = "build/test-usb-%s.img" % a.tag
    run(["bash", "make-disk.sh", img], env=dict(os.environ, GRUB_CFG=cfg), stdout=subprocess.DEVNULL)

    stick1, stick2 = "build/usb-stick1-%s.img" % a.tag, "build/usb-stick2-%s.img" % a.tag
    make_stick(stick1, "STICK1", "gpt", 32, {"HELLO.TXT": b"hello from usb\n"})
    make_stick(stick2, "STICK2", "dos", 16, {"TWO.TXT": b"second stick\n"})

    code = (glob.glob("/usr/share/edk2/ovmf/OVMF_CODE.fd") + glob.glob("/usr/share/OVMF/OVMF_CODE_4M.fd") +
            glob.glob("/usr/share/OVMF/OVMF_CODE.fd"))[0]
    vars_ = (glob.glob("/usr/share/edk2/ovmf/OVMF_VARS.fd") + glob.glob("/usr/share/OVMF/OVMF_VARS_4M.fd") +
             glob.glob("/usr/share/OVMF/OVMF_VARS.fd"))[0]
    vars_run = "build/test-usb-vars-%s.fd" % a.tag
    shutil.copy(vars_, vars_run)

    port = 21000 + (os.getpid() % 2000) * 2
    mon_path = "build/usb-monitor-%s.sock" % a.tag
    if os.path.exists(mon_path):
        os.remove(mon_path)
    ser_l = socket.socket()
    ser_l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ser_l.bind(("127.0.0.1", port))
    ser_l.listen(1)
    qemu = os.environ.get("QEMU", "qemu-system-x86_64")
    cmd = [qemu, "-m", "256", "-smp", str(a.smp), "-display", "none", "-no-reboot",
           "-drive", "if=pflash,format=raw,readonly=on,file=" + code, "-drive", "if=pflash,format=raw,file=" + vars_run,
           "-drive", "file=%s,format=raw" % img,
           "-device", "qemu-xhci,id=xhci",
           "-drive", "if=none,id=stick1,format=raw,file=" + stick1,
           "-device", "usb-storage,bus=xhci.0,drive=stick1,id=s1",
           "-drive", "if=none,id=stick2,format=raw,file=" + stick2,
           "-monitor", "unix:%s,server,nowait" % mon_path,
           "-serial", "tcp:127.0.0.1:%d" % port]
    q = subprocess.Popen(cmd)
    ser_l.settimeout(30)
    ser, _ = ser_l.accept()
    ser.setblocking(False)
    log = bytearray()
    log_path = "build/test-usb-%s.log" % a.tag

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

    def sh(command, timeout=20):
        """Runs a shell command, returns its output (up to the end marker)"""
        start = len(log)
        ser.setblocking(True)
        ser.sendall(command.encode() + b"\n" + b"echo @@DO''NE@@\n")
        ser.setblocking(False)
        wait_log("@@DONE@@", timeout, start)
        out = log[start:].decode(errors="replace")
        return out.split("@@DONE@@")[0]

    def monitor(line):
        m = socket.socket(socket.AF_UNIX)
        m.connect(mon_path)
        m.settimeout(2)
        time.sleep(0.2)
        try:
            m.recv(4096)
        except socket.timeout:
            pass
        m.sendall(line.encode() + b"\n")
        time.sleep(0.5)
        m.close()

    try:
        check("boot to the shell", wait_log("init: starting", a.timeout) and wait_log("\n", 5))
        time.sleep(2)
        check("drive found at boot", b"usb-storage: usb0:" in log)
        check("drive mounted at boot", b"Mounted usb0 on /mnt/usb0" in log)
        out = sh("cat /proc/usb")
        check("/proc/usb lists the drive", "driver: usb-storage" in out and "connected" in out)
        out = sh("cat /proc/disks")
        check("/proc/disks lists usb0", re.search(r"usb0\s+usb\s+", out) is not None)
        out = sh("cat /mnt/usb0/HELLO.TXT")
        check("read a file", "hello from usb" in out)
        out = sh("echo written by myos > /mnt/usb0/NEW.TXT")
        out = sh("cat /mnt/usb0/NEW.TXT")
        check("write a small file", "written by myos" in out)
        sh("cat /apps/sh > /mnt/usb0/SH.BIN", 60)
        out = sh("wc /mnt/usb0/SH.BIN", 60)
        size = os.path.getsize("build/bin/sh")
        check("write a big file", re.search(r"\b%d\b" % size, out) is not None, "size %d" % size)

        # Hotplug: a second drive
        start = len(log)
        monitor("device_add usb-storage,bus=xhci.0,drive=stick2,id=s2")
        check("second drive mounted when plugged in", wait_log("Mounted usb1 on /mnt/usb1", 20, start))
        out = sh("cat /mnt/usb1/TWO.TXT")
        check("read the second drive", "second stick" in out)
        start = len(log)
        monitor("device_del s2")
        check("second drive unmounted when pulled out", wait_log("usb1: unmounted /mnt/usb1", 20, start))
        out = sh("cat /mnt/usb1/TWO.TXT")
        check("its files are gone", "second stick" not in out)
        start = len(log)
        # QEMU drops a -drive with its device: the image is added again
        monitor("drive_add 0 if=none,id=stick2b,format=raw,file=" + stick2)
        monitor("device_add usb-storage,bus=xhci.0,drive=stick2b,id=s3")
        check("plugged in again: same name", wait_log("Mounted usb1 on /mnt/usb1", 20, start))
        out = sh("cat /mnt/usb1/TWO.TXT")
        check("read it again", "second stick" in out)
        out = sh("cat /mnt/usb0/HELLO.TXT")
        check("the first drive still works", "hello from usb" in out)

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
    check("small file on the drive (host)", read_file(stick1, "NEW.TXT") == b"written by myos\n")
    with open("build/bin/sh", "rb") as f:
        sh_bin = f.read()
    # (cat shows NUL bytes as dots)
    check("big file on the drive (host)", read_file(stick1, "SH.BIN") == sh_bin.replace(b"\0", b"."))
    part = "build/usb-part-%s.tmp" % a.tag
    run(["dd", "if=" + stick1, "of=" + part, "bs=1M", "skip=1", "status=none"])
    r = subprocess.run(["fsck.fat", "-n", part], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    os.remove(part)
    check("filesystem consistent (fsck.fat)", r.returncode == 0, r.stdout.decode(errors="replace").strip()[-200:])
    print("usb test (%s): %s (log: %s)" % (a.tag, "passed" if failures == 0 else "%d FAILED" % failures, log_path))
    sys.exit(1 if failures else 0)

if __name__ == "__main__":
    main()
