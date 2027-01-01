#!/usr/bin/env python3
"""
make test T=boot-menu: the menu of the EFI loader, driven through the serial console.

A second drive carries another system (boot-menu-app.c, it reports how it was started). First
MENU.CFG starts it after the countdown as a kernel with options and two initrd files. It
registers itself as Fedora and Windows and restarts with the loader on its own drive, as
tools/boot-install.sh installs it. That menu must take MyOS from the first drive and show both, and the two
kernels of loader/entries, the newer one first and without the one that lacks its file. Fedora starts
from the menu and fails, which must lead back to it. The drive has a partition with BitLocker,
so Windows must be started by the firmware. The loader is not the first boot entry, so it has
to ask for its next start. Then MyOS starts with an edited command line.

Usage: test/boot-menu-test.py image
"""
import glob, os, re, subprocess, sys, threading, time

DIR = "build/test"
LOG = DIR + "/boot-menu-serial.log"
OTHER = DIR + "/boot-menu-other.img"
ESP = 2048 * 512
LOADER = os.environ.get("EFI_LOADER", "build/uefi/x86_64-unknown-uefi/release/BOOTX64.efi")
UP, DOWN, ENTER = b"\x1b[A", b"\x1b[B", b"\r"

MENU = """timeout=3
default=Other kernel
[Other kernel]
linux=/kernel.efi
initrd=/one.img
initrd=/two.img
options=root=/dev/sda2 ro
[Missing]
efi=/missing.efi
"""

def run(*command):
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL, env=dict(os.environ, MTOOLS_SKIP_CHECK="1"))

def make_other_drive():
    app = DIR + "/boot-menu-app.efi"
    run(os.environ.get("CC", "clang"), "--target=x86_64-unknown-windows", "-ffreestanding", "-fshort-wchar", "-mno-red-zone",
        "-mno-stack-arg-probe", "-O2", "-Wall", "-Werror", "-nostdlib", "-fuse-ld=lld", "-Wl,-entry:efi_main",
        "-Wl,-subsystem:efi_application", "-o", app, "test/boot-menu-app.c")
    with open(OTHER, "wb") as f:
        f.truncate(40 << 20)
    subprocess.run(["sfdisk", "-q", OTHER], check=True, text=True,
                   input="label: gpt\nstart=2048, size=69632, type=U\nstart=71680, size=2048\n")
    run("mformat", "-i", "%s@@%d" % (OTHER, ESP), "-F", "-c", "1", "-T", "69632", "::")
    where = ["-i", "%s@@%d" % (OTHER, ESP)]
    for name in "one", "two":
        with open("%s/boot-menu-%s.img" % (DIR, name), "w") as f:
            f.write(name)
        run("mcopy", *where, f.name, "::/%s.img" % name)
    run("mmd", *where, "::/loader", "::/loader/entries", "::/EFI", "::/EFI/MyOS", "::/EFI/fedora", "::/EFI/Microsoft", "::/EFI/Microsoft/Boot")
    run("mcopy", *where, LOADER, "::/EFI/MyOS/MYOSX64.EFI")
    for path in "kernel.efi", "EFI/fedora/shimx64.efi", "EFI/Microsoft/Boot/bootmgfw.efi":
        run("mcopy", *where, app, "::/" + path)
    for version, kernel in ("6.9.1", "/kernel.efi"), ("6.10.0", "/kernel.efi"), ("6.11.0", "/removed.efi"):
        entry = "%s/boot-menu-%s.conf" % (DIR, version)
        with open(entry, "w") as f:
            f.write("title Distribution\nversion %s\nsort-key other\nlinux %s\ninitrd /one.img\n" % (version, kernel))
        run("mcopy", *where, entry, "::/loader/entries/")
    with open(OTHER, "r+b") as f:
        f.seek(71680 * 512 + 3)
        f.write(b"-FVE-FS-")

class Machine:
    def __init__(self, image):
        code, variables = (next(path for path in (
            "/usr/share/edk2/ovmf/OVMF_%s.fd" % part, "/usr/share/OVMF/OVMF_%s_4M.fd" % part,
            "/usr/share/OVMF/OVMF_%s.fd" % part) if os.path.exists(path)) for part in ("CODE", "VARS"))
        run("cp", variables, DIR + "/boot-menu-vars.fd")
        self.qemu = subprocess.Popen([
            os.environ.get("QEMU", "qemu-system-x86_64"), "-machine", "q35", "-device", "intel-iommu,aw-bits=48,caching-mode=on", "-cpu", "max", "-m", "512", "-display", "none",
            "-drive", "if=pflash,format=raw,readonly=on,file=" + code,
            "-drive", "if=pflash,format=raw,file=%s/boot-menu-vars.fd" % DIR,
            "-drive", "file=%s,format=raw,if=none,id=disk" % image, "-device", "nvme,drive=disk,serial=TEST",
            "-drive", "file=%s,format=raw,if=none,id=other" % OTHER, "-device", "ide-hd,drive=other",
            "-net", "none", "-serial", "stdio"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.output, self.position = b"", 0
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        with open(LOG, "wb", buffering=0) as log:
            while data := self.qemu.stdout.read1(4096):
                log.write(data)
                self.output += data

    def expect(self, name, pattern, seconds=30):
        """Waits for it in what came after the last one"""
        end = time.time() + seconds
        while time.time() < end:
            if match := re.compile(pattern.encode()).search(self.output, self.position):
                self.position = match.end()
                print("ok  : " + name)
                return
            time.sleep(0.05)
        sys.exit("FAIL: %s: no %r (see %s)" % (name, pattern, LOG))

    def press(self, *keys):
        for key in keys:
            self.qemu.stdin.write(key)
            self.qemu.stdin.flush()
            time.sleep(0.2)     # a lone Esc and the start of an arrow key differ by time

def main():
    image = sys.argv[1]
    make_other_drive()
    config = DIR + "/boot-menu.cfg"
    with open(config, "w") as f:
        f.write(MENU)
    run("mcopy", "-o", "-i", "%s@@%d" % (image, ESP), config, "::/EFI/MyOS/MENU.CFG")
    machine = Machine(image)
    try:
        machine.expect("a file that is not there is reported", "Missing: there is no file .missing.efi")
        machine.expect("the default starts after the countdown, with options and initrd",
                       r"OTHER \\kernel.efi options=root=/dev/sda2 ro initrd=one.two. ")
        machine.expect("installed systems are in the menu of the installed loader", r" MyOS +\S+ Distribution \(6.10.0\) +\S+ Distribution \(6.9.1\) +\S+ Fedora.*Windows Boot Manager.*starts in 5 s")
        machine.press(DOWN, DOWN, DOWN, ENTER)
        machine.expect("Fedora starts from the menu", r"OTHER \\EFI\\fedora\\shimx64.efi options= initrd= next=menu by menu")
        machine.expect("a system that failed leads back to the menu", "Fedora did not start: ABORTED")
        machine.press(DOWN, ENTER)
        machine.expect("Windows with BitLocker is started by the firmware",
                       r"OTHER \\EFI\\Microsoft\\Boot\\bootmgfw.efi options=WINDOWS initrd= by firmware")
        machine.expect("the menu is back", "starts in 3 s")
        machine.press(UP, b"e", b" ", b"x", b"y", b"\b", ENTER)
        machine.expect("MyOS starts with the edited options", "MyOS x86_64, command line: root=[^\r\n]* single x\r?\n")
    finally:
        machine.qemu.kill()
    print("boot menu test: passed")

main()
