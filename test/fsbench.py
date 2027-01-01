#!/usr/bin/env python3
"""
How fast files are: starts system/tests/fsbench in MyOS on a second disk with files that
this script makes. Not a test, `make test` doesn't run it.

  python3 test/fsbench.py                    ext4 on NVMe, three boots, the median of each case
  python3 test/fsbench.py --fs fat --disk ahci --boots 1
  python3 test/fsbench.py --json new.json --compare old.json

The commands to the disk are the same on every machine. The times are of QEMU: compare
only those of one machine, best with nothing else running.
"""
import argparse, glob, json, os, re, shutil, statistics, subprocess, sys, threading

DIR = "build/fsbench"
LINE = re.compile(r"^bench (.{16}) +([\d.]+) (us|MB/s)(?: +(\d+) reads +(\d+) writes)?", re.M)

def firmware(kind):
    return (glob.glob("/usr/share/edk2/ovmf/OVMF_%s.fd" % kind) + glob.glob("/usr/share/OVMF/OVMF_%s_4M.fd" % kind) +
            glob.glob("/usr/share/OVMF/OVMF_%s.fd" % kind))[0]

def make_files(top):
    shutil.rmtree(top, ignore_errors=True)
    os.makedirs(top + "/many")
    for i in range(4):
        with open("%s/big%d" % (top, i), "wb") as f:
            f.write(os.urandom(24 << 20))
    for d in range(20):
        os.makedirs("%s/tree/d%d" % (top, d))
        for i in range(50):
            with open("%s/tree/d%d/f%d" % (top, d, i), "wb") as f:
                f.write(os.urandom(3000))
    for i in range(2000):
        open("%s/many/file-%d" % (top, i), "w").close()

def make_disk(path, fs, top):
    if os.path.exists(path):
        os.remove(path)
    with open(path, "wb") as f:
        f.truncate(256 << 20)
    if fs == "ext4":
        subprocess.run(["mkfs.ext4", "-q", "-F", "-b", "4096", "-d", top, path], check=True)
    else:
        subprocess.run(["mkfs.fat", "-F", "32", path], check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["mcopy", "-s", "-i", path] + sorted(glob.glob(top + "/*")) + ["::"], check=True)

def boot(a, disk):
    """The cases of one boot: {name: (value, unit, reads, writes)}"""
    run, vars_ = DIR + "/run.img", DIR + "/vars.fd"
    shutil.copy(disk, run)
    shutil.copy(firmware("VARS"), vars_)
    system = DIR + "/system.img"
    device = {"nvme": ["-device", "nvme,drive=data,serial=DATA"],
              "ahci": ["-device", "ahci,id=ahci", "-device", "ide-hd,drive=data,bus=ahci.0"]}[a.disk]
    q = subprocess.Popen(["qemu-system-x86_64", "-machine", "q35", "-device", "intel-iommu,aw-bits=48,caching-mode=on", "-cpu", "max", "-m", "1024", "-smp", str(a.cpus), "-display", "none",
        "-no-reboot", "-drive", "if=pflash,format=raw,readonly=on,file=" + firmware("CODE"),
        "-drive", "if=pflash,format=raw,file=" + vars_,
        "-drive", "file=%s,format=raw,if=none,id=disk" % system, "-device", "nvme,drive=disk,serial=SYSTEM",
        "-drive", "file=%s,format=raw,if=none,id=data" % run] + device + ["-serial", "stdio"],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    timer = threading.Timer(a.timeout, q.kill)
    timer.start()
    text, where = "", None
    for line in iter(q.stdout.readline, b""):
        text += line.decode(errors="replace").replace("\r", "")
        found = re.search(r"Mounted (?!nvme0p?\d? )\S+ on (/mnt/\S+)", text)
        if where is None and found and "init: starting" in text:
            where = found.group(1)
            q.stdin.write(("fsbench %s\nhalt\n" % where).encode())
            q.stdin.flush()
    timer.cancel()
    q.wait()
    with open(DIR + "/serial.log", "w") as f:
        f.write(text)
    if "fsbench: done" not in text:
        sys.exit("fsbench: it didn't finish, see %s/serial.log\n%s" % (DIR, text[-600:]))
    return {m[1].strip(): (float(m[2]), m[3], int(m[4] or 0), int(m[5] or 0)) for m in LINE.finditer(text)}

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fs", choices=["ext4", "fat"], default="ext4")
    ap.add_argument("--disk", choices=["nvme", "ahci"], default="nvme")
    ap.add_argument("--boots", type=int, default=3)
    ap.add_argument("--cpus", type=int, default=2)
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--json", help="keep the results in this file")
    ap.add_argument("--compare", help="results to compare with")
    a = ap.parse_args()
    os.makedirs(DIR, exist_ok=True)
    make_files(DIR + "/files")
    disk = "%s/%s.img" % (DIR, a.fs)
    make_disk(disk, a.fs, DIR + "/files")
    subprocess.run(["bash", "tools/make-disk.sh", DIR + "/system.img"], check=True, stdout=subprocess.DEVNULL,
                   env=dict(os.environ, BOOT_ARGS="single"))
    boots = [boot(a, disk) for _ in range(a.boots)]
    result = {name: [statistics.median(b[name][0] for b in boots)] + list(boots[-1][name][1:]) for name in boots[0]}
    old = json.load(open(a.compare)) if a.compare else {}
    for name, (value, unit, reads, writes) in result.items():
        line = "%-17s %9.1f %-4s %6d reads %6d writes" % (name, value, unit, reads, writes)
        if name in old:
            was = old[name]
            line += "   was %9.1f %6d %6d  x%.1f" % (was[0], was[2], was[3],
                                                    value / was[0] if unit == "MB/s" else was[0] / value)
        print(line)
    if a.json:
        json.dump(result, open(a.json, "w"), indent=1)

main()
