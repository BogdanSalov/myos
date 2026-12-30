"""One-time real QEMU framebuffer capture; no changes to guest UI."""
import glob
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import time
from PIL import Image

out = Path("screenshots").resolve()
out.mkdir(exist_ok=True)
build = Path("build").resolve()
sock = build / "ui-once.qmp"
sock.unlink(missing_ok=True)
pairs = [
    ("/usr/share/OVMF/OVMF_CODE_4M.fd", "/usr/share/OVMF/OVMF_VARS_4M.fd"),
    ("/usr/share/OVMF/OVMF_CODE.fd", "/usr/share/OVMF/OVMF_VARS.fd"),
    ("/usr/share/edk2/ovmf/OVMF_CODE.fd", "/usr/share/edk2/ovmf/OVMF_VARS.fd"),
]
code, vars_template = next((c,v) for c,v in pairs if Path(c).exists() and Path(v).exists())
vars_file = build / "ui-once-vars.fd"
shutil.copyfile(vars_template, vars_file)
log = out / "serial.log"
err = (out / "qemu.log").open("w")
vm = subprocess.Popen([
    "qemu-system-x86_64", "-machine", "q35", "-accel", "tcg", "-cpu", "max",
    "-m", "1024", "-smp", "2", "-vga", "std", "-display", "none", "-no-reboot",
    "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
    "-drive", f"if=pflash,format=raw,file={vars_file}",
    "-drive", f"file={build/'myos.img'},format=raw,if=none,id=disk,snapshot=on",
    "-device", "nvme,drive=disk,serial=MYOSUI",
    "-netdev", "user,id=n0", "-device", "e1000e,netdev=n0",
    "-serial", f"file:{log}", "-qmp", f"unix:{sock},server=on,wait=off",
], stdout=err, stderr=err)

class QMP:
    def __init__(self):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.settimeout(15)
        self.s.connect(str(sock))
        self.f = self.s.makefile("rb")
        self.f.readline()
        self.call("qmp_capabilities")
    def call(self, cmd, **args):
        self.s.sendall((json.dumps({"execute":cmd,"arguments":args})+"\n").encode())
        while True:
            line = self.f.readline()
            if not line:
                raise RuntimeError("QMP disconnected")
            r = json.loads(line)
            if "error" in r:
                raise RuntimeError(r["error"])
            if "return" in r:
                return r["return"]
    def hmp(self, cmd):
        result = self.call("human-monitor-command", **{"command-line":cmd})
        if result and ("unknown command" in result or "invalid" in result.lower()):
            raise RuntimeError(result)
        return result
    def capture(self, name):
        ppm = out / (name+".ppm")
        self.call("screendump", filename=str(ppm))
        with Image.open(ppm) as im:
            size = im.size
            im.save(out / (name+".png"))
        ppm.unlink()
        print(f"Captured {name}: {size}", flush=True)
        return size
    def key(self, key):
        self.hmp("sendkey "+key+" 80")
        time.sleep(.18)
    def move(self, dx,dy):
        self.hmp(f"mouse_move {dx} {dy}")
        time.sleep(.07)
    def start_menu(self, w,h):
        # PS/2 relative mouse: first clamp to bottom-left, then move inside START.
        for _ in range(max(w,h)//100+4):
            self.move(-100,100)
        self.move(36,-15)
        self.hmp("mouse_button 1")
        time.sleep(.15)
        self.hmp("mouse_button 0")
        time.sleep(1.5)
    def launch(self, word):
        for ch in word:
            self.key("spc" if ch==" " else ch)
        self.key("ret")
        time.sleep(5)

q = None
try:
    for _ in range(150):
        if sock.exists():
            break
        if vm.poll() is not None:
            raise RuntimeError("QEMU exited before QMP became available")
        time.sleep(.2)
    q=QMP()
    # Capture a series of real frames; serial log is retained for validation.
    # Give the graphical boot a bounded interval on software-emulated CI.
    for delay in (15,20,25,30):
        time.sleep(delay)
        w,h=q.capture("boot-%03d" % delay)
        serial=log.read_text(errors="replace") if log.exists() else ""
        if "PANIC" in serial:
            raise RuntimeError("Guest kernel panic; see serial.log")
    w,h=q.capture("01-desktop")
    q.start_menu(w,h)
    q.capture("02-start-menu")
    q.launch("files")
    q.capture("03-file-manager")
    q.start_menu(w,h)
    q.launch("text editor")
    q.capture("04-text-editor")
    q.start_menu(w,h)
    q.launch("settings")
    q.capture("05-settings")
    q.start_menu(w,h)
    q.launch("web browser")
    q.capture("06-browser")
finally:
    if q is not None:
        try: q.call("quit")
        except Exception: pass
    try: vm.wait(timeout=10)
    except subprocess.TimeoutExpired:
        vm.kill()
        vm.wait()
    err.close()
