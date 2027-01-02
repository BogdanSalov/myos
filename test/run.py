#!/usr/bin/env python3
"""
make test: runs tests, several at a time, each in its own QEMU with its own copy of
build/myos.img.

  make test                        systest on 2 CPUs, shared by three machines
  make test T=net                  one test; T="net tls": two
  make test T=memtest              one program of systest (system/tests/<name>), or some
  make test T="objtest:ports fstest"
                                   of its groups (test_groups in <name>.c)
  make test T=all                  everything below
  make test CPUS=4                 another number of CPUs for systest
  make test JOBS=1                 one machine at a time (JOBS: how many CPUs of the
                                   build machine may be used, normally all)

A test that fails is run once more alone: a machine that had to wait for its CPU can
miss a time limit. If it passes then, the summary says so. The whole output of a test is
in build/test/<name>.txt.
"""
import argparse, os, re, shutil, subprocess, sys, threading, time

DIR = "build/test"
ESP = 2048 * 512            # the first partition of tools/make-disk.sh

# systest in parts that take about the same time; the third has every other program, new ones
# too. `objtest: group ... took` in the logs shows the times
SYSTEST_PARTS = {
    "systest-1": "proctest;threadtest",
    "systest-2": "objtest;fstest",
}
SYSTEST_PARTS["systest-3"] = "-" + ";".join(SYSTEST_PARTS.values())

class Test:
    """command: {img} = a copy of the image that boots with the words of boot added.
    seconds: about how long it takes, the longest start first. cpus: how many of the build
    machine's it keeps busy; half a one when it mostly waits"""
    def __init__(self, command, seconds, cpus, boot=None, env=None):
        self.command, self.seconds, self.cpus, self.boot, self.env = command, seconds, cpus, boot, env or {}

def systest(programs, cpus, name):
    return Test("sh test/run-test.sh {img} %d" % cpus, 17, min(cpus, 2), "autotest systest=" + programs,
                {"TEST_NAME": name})

def all_tests(cpus):
    tests = {name: systest(programs, cpus, name) for name, programs in SYSTEST_PARTS.items()}
    tests.update({
        "iommu":     Test("sh test/run-test.sh {img} %d" % cpus, 17, min(cpus, 2), "autotest systest=devtest;fstest",
                          {"TEST_NAME": "iommu", "QEMU_IOMMU": "amd-iommu"}),
        "desktop":   Test("sh test/desktop-e2e-test.sh {img}", 7, 2, "desktop-test"),
        "gui":       Test("sh test/gui-e2e-test.sh {img} optimized", 10, 2, "guitest-optimized"),
        "gui-base":  Test("sh test/gui-e2e-test.sh {img} baseline", 11, 2, "guitest-baseline"),
        "boot-menu": Test("python3 test/boot-menu-test.py {img}", 20, 1, "single"),
        "net":       Test("python3 test/net-test.py {img}", 35, 0.5, "single"),
        "tls":       Test("python3 test/tls-test.py {img}", 10, 0.5, "single ip=qemu"),
        "wifi":      Test("python3 test/wifi-test.py {img}", 32, 0.5, ""),
        "usb":       Test("python3 test/usb-test.py", 11, 0.5),
        "usb-hid":   Test("python3 test/usb-hid-test.py", 19, 0.5),
        "usb-root":  Test("sh test/usb-root-test.sh", 11, 2),
        # On this machine, without QEMU. The one of ext4 uses all CPUs by itself
        "host-gui":  Test("bash test/gui-incremental-test.sh", 30, 1),
        "host-shell": Test("sh test/shell-start-state-test.sh", 10, 1),
        "host-mm":   Test("sh test/mm-test.sh", 2, 1),
        "host-heap": Test("sh test/heap-test.sh", 2, 1),
        "host-wifi": Test("sh test/wifi-host-test.sh", 3, 1),
        "host-files": Test("sh test/files-archive-test.sh", 2, 1),
        "host-ext4": Test("bash test/ext4-test.sh", 55, os.cpu_count()),
    })
    return tests

def choose(words, cpus):
    tests = all_tests(cpus)
    chosen = {}
    programs = []
    for word in words:
        if word == "all":
            chosen.update(tests)
        elif word == "systest":
            chosen.update((name, tests[name]) for name in SYSTEST_PARTS)
        elif word in tests:
            chosen[word] = tests[word]
        elif os.path.isdir("system/tests/" + word.split(":")[0]):
            programs.append(word)
        else:
            sys.exit("test: there is no test %s. The tests: all systest %s, and the programs of systest: "
                     "memtest, memtest:mmap,shm..." % (word, " ".join(tests)))
    if programs:
        chosen["systest"] = systest(";".join(programs), cpus, "systest")
    return chosen

def make_image(name, boot):
    """The image with its own words on the kernel command line, instead of the BOOT_ARGS
    it was made with"""
    img = "%s/%s.img" % (DIR, name)
    subprocess.run(["cp", "--sparse=always", "build/myos.img", img], check=True)
    env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
    where = ["-i", "%s@@%d" % (img, ESP)]
    old = subprocess.run(["mtype"] + where + ["::/EFI/MyOS/BOOT.CFG"], check=True, capture_output=True, text=True, env=env).stdout
    root = next(word for word in old.split() if word.startswith("root="))
    cfg = "%s/%s.cfg" % (DIR, name)
    with open(cfg, "w") as f:
        f.write((root + " " + boot).strip())
    subprocess.run(["mcopy", "-o"] + where + [cfg, "::/EFI/MyOS/BOOT.CFG"], check=True, env=env)
    return img

def run(name, test):
    """(passed, seconds)"""
    begin = time.time()
    command = test.command
    img = make_image(name, test.boot) if test.boot is not None else None
    with open("%s/%s.txt" % (DIR, name), "w") as out:
        status = subprocess.run(command.format(img=img).split(), stdin=subprocess.DEVNULL, stdout=out, stderr=out,
                                env=dict(os.environ, **test.env)).returncode
    if img:
        os.unlink(img)
    return status == 0, time.time() - begin

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("tests", nargs="*", default=["systest"])
    ap.add_argument("--cpus", type=int, default=2)
    ap.add_argument("--jobs", type=int, default=os.cpu_count())
    a = ap.parse_args()
    waiting = choose(a.tests, a.cpus)
    os.makedirs(DIR, exist_ok=True)
    changed = threading.Condition()
    free, running, failed = a.jobs, 0, []
    begin = time.time()

    def work(name, test, need):
        nonlocal free, running
        ok, seconds = False, 0
        try:
            ok, seconds = run(name, test)
        finally:
            with changed:
                print("%-10s %s %5.1f s" % (name, "passed" if ok else "FAILED", seconds), flush=True)
                if not ok:
                    failed.append((name, test))
                free += need
                running -= 1
                changed.notify()

    for name, test in sorted(waiting.items(), key=lambda t: -t[1].seconds):
        need = min(test.cpus, a.jobs)
        with changed:
            changed.wait_for(lambda: free >= need)
            free -= need
            running += 1
        threading.Thread(target=work, args=(name, test, need)).start()
    with changed:
        changed.wait_for(lambda: running == 0)

    broken = []
    for name, test in failed:
        os.replace("%s/%s.txt" % (DIR, name), "%s/%s-first.txt" % (DIR, name))
        ok, seconds = run(name, test) if len(waiting) > 1 else (False, 0)
        if ok:
            print("%-10s passed %5.1f s alone, after a failure: %s/%s-first.txt" % (name, seconds, DIR, name))
            continue
        broken.append(name)
        log = "%s/%s%s.txt" % (DIR, name, "" if seconds else "-first")
        with open(log, errors="replace") as f:
            text = [line.rstrip() for line in f if line.strip()]
        print("%-10s FAILED, %s ends with:" % (name, log))
        print("\n".join("    " + line for line in text[-15:]))
    print("%d of %d tests passed in %d s%s" % (len(waiting) - len(broken), len(waiting), time.time() - begin,
                                               ": failed " + " ".join(broken) if broken else ""))
    sys.exit(1 if broken else 0)

main()
