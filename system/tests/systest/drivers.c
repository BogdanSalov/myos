/*
 * systest: drivers in user space: the device objects (kernel/proc/hwdev.c,
 * interrupt.c), libdriver, devmgr and the edu driver. test_drivers(check) is called by
 * main in systest.c; QEMU needs -device edu (test/run-test.sh has it).
 * "systest drvbench" measures (not part of the tests)
 */

#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/mman.h>
#include <libsys.h>
#include <driver_client.h>
#include "../../drivers/edu/edu.h"

typedef void (*check_fn)(char *what, int ok);
static check_fn check;

#define DEVICE      "edu0"
#define DEPTH       8

static mx_status_t list(uint32_t index, devmgr_record_t *r) {
    mx_handle_t root, devmgr;
    mx_status_t st = mx_svc_root(&root);
    if(st == MX_OK)
        st = mx_svc_connect(root, DEVMGR_SERVICE, &devmgr);
    if(st != MX_OK)
        return st;
    devmgr_msg_t m = { .op = DEVMGR_OP_LIST, .value = index };
    st = devmgr_call(devmgr, &m, NULL);
    *r = m.record;
    mx_handle_close(devmgr);
    return st;
}

static mx_status_t connect_edu(drv_conn_t *c) {
    mx_handle_t ch;
    mx_status_t st = devmgr_open(DEVICE, MX_SEC(5), &ch);
    return st == MX_OK ? drv_connect(c, ch, DEPTH, sizeof(edu_request_t), sizeof(edu_reply_t)) : st;
}

static mx_status_t ask(drv_conn_t *c, uint32_t op, uint64_t a, uint64_t b, uint64_t len, uint64_t *value) {
    edu_request_t q = { 1, op, { a, b, len } };
    edu_reply_t r;
    mx_status_t st = drv_call(c, &q, &r, MX_SEC(5));
    if(st == MX_OK && value)
        *value = r.value;
    return st == MX_OK ? r.status : st;
}

// A device without a driver, taken by this process itself
static void test_device_object(void) {
    mx_handle_t dev = MX_HANDLE_INVALID, other, vmo, pin;
    static mx_device_info_t devs[64];
    mx_handle_t system = MX_HANDLE_INVALID;
    uint32_t i = 0, count = 0, value = 0;
    mx_system_open(&system);
    mx_object_query(system, MX_INFO_DEVICES, devs, sizeof(devs), &count, NULL);
    mx_handle_close(system);
    while(i < count && ((devs[i].flags & MX_DEVICE_TAKEN) || mx_device_open(i, 0, &dev) != MX_OK))
        i++;
    if(dev == MX_HANDLE_INVALID) {
        printf("no PCI device without a driver: skipped\n");
        return;
    }
    check("a device has one driver at a time", mx_device_open(i, 0, &other) == MX_ERR_BUSY);
    check("a driver reads the configuration space but can't move the device",
          mx_pci_config_read(dev, 0, 2, &value) == MX_OK && value == devs[i].pci.vendor &&
          mx_pci_config_write(dev, 0x10, 4, 0) == MX_ERR_NOT_PERMITTED);
    mx_dma_seg_t seg;
    uint32_t n = 0;
    int ok = mx_vmo_create_contiguous(dev, 5 * 4096, 0xFFFFFFFF, &vmo) == MX_OK &&
             mx_dma_pin(dev, vmo, MX_DMA_WRITE, 0, 5 * 4096, 0xFFFFFFFF, &seg, 1, &n, &pin) == MX_OK &&
             n == 1 && seg.len == 5 * 4096;
    check("contiguous memory is one piece for the device", ok);
    if(ok) {
        check("memory above what the device reaches is refused",
              mx_dma_pin(dev, vmo, MX_DMA_WRITE, 0, 4096, 4095, &seg, 1, &n, &other) == MX_ERR_OUT_OF_RANGE);
        mx_handle_close(pin);       // like a driver that died: not unpinned
        mx_handle_close(vmo);
    }
    mx_handle_close(dev);
    ok = mx_device_open(i, 0, &dev) == MX_OK;
    check("a closed device can be opened again", ok);
    if(ok)
        mx_handle_close(dev);
}

static void test_copy(drv_conn_t *c) {
    mx_handle_t vmo;
    uint8_t *p;
    if(mx_vmo_create(4 * 4096, 0, &vmo) != MX_OK ||
       mx_vmo_map(vmo, NULL, 0, 4 * 4096, MX_VM_PERM_READ | MX_VM_PERM_WRITE, (void **) &p) != MX_OK) {
        check("memory for the device", 0);
        return;
    }
    for(int i = 0; i < 1000; i++)
        p[100 + i] = (uint8_t) (i * 7);
    int ok = drv_attach(c, 3, vmo, DRV_BUFFER_READ | DRV_BUFFER_WRITE) == MX_OK &&
             ask(c, EDU_OP_COPY, EDU_PLACE(3, 100), EDU_PLACE(3, 3 * 4096 + 8), 1000, NULL) == MX_OK;
    check("the device copies inside a client's own memory",
          ok && memcmp(p + 100, p + 3 * 4096 + 8, 1000) == 0 && p[3 * 4096 + 8 + 1000] == 0);
    check("a request outside of the buffer is refused",
          ask(c, EDU_OP_COPY, EDU_PLACE(3, 4 * 4096), EDU_PLACE(3, 0), 8, NULL) == MX_ERR_INVALID_ARGS &&
          ask(c, EDU_OP_COPY, EDU_PLACE(2, 0), EDU_PLACE(3, 0), 8, NULL) == MX_ERR_INVALID_ARGS);
    munmap(p, 4 * 4096);
    mx_handle_close(vmo);
}

void test_drivers(check_fn check_) {
    check = check_;
    test_device_object();
    devmgr_record_t r = { .name = "" };
    uint32_t i = 0;
    while(list(i, &r) == MX_OK && strcmp(r.name, DEVICE) != 0)
        i++;
    drv_conn_t c;
    if(strcmp(r.name, DEVICE) != 0) {
        printf("no " DEVICE " (QEMU -device edu, devmgr): skipped\n");
        return;
    }
    int ok = connect_edu(&c) == MX_OK;
    check("devmgr leads a client to the driver of " DEVICE, ok);
    if(!ok)
        return;
    uint64_t value = 0;
    check("a driver in user space gets a request, the device and its interrupt",
          ask(&c, EDU_OP_FACTORIAL, 10, 0, 0, &value) == MX_OK && value == 3628800);
    // More at once than the device takes: the rest waits in the ring
    int sum = 0;
    for(uint32_t k = 0; k < DEPTH; k++) {
        edu_request_t q = { k, EDU_OP_FACTORIAL, { k + 1 } };
        ok &= drv_submit(&c, &q) == MX_OK;
    }
    edu_request_t extra = { 0 };
    ok &= drv_submit(&c, &extra) == MX_ERR_SHOULD_WAIT;
    for(uint32_t k = 0, f = 1; k < DEPTH; k++) {
        edu_reply_t a;
        if(drv_wait(&c, &a, MX_SEC(5)) != MX_OK)
            break;
        sum += a.id == k && a.value == f && a.status == MX_OK;
        f *= k + 2;
    }
    check("a full ring of requests is answered in order", ok && sum == DEPTH);
    test_copy(&c);

    // The driver dies while the device works for it
    list(i, &r);
    edu_request_t q = { 1, EDU_OP_COPY, { EDU_PLACE(3, 0), EDU_PLACE(3, 4096), 64 } };
    edu_reply_t a;
    drv_submit(&c, &q);
    drv_flush(&c);
    mx_nanosleep(MX_MSEC(20));
    uint32_t restarts = r.restarts;
    ok = r.pid > 0 && kill(r.pid, SIGKILL) == 0;
    check("a client hears that the driver died", ok && drv_wait(&c, &a, MX_SEC(5)) == MX_ERR_PEER_CLOSED);
    drv_disconnect(&c);
    ok = connect_edu(&c) == MX_OK;
    check("devmgr starts it again and the device works", ok && list(i, &r) == MX_OK && r.restarts == restarts + 1 &&
          ask(&c, EDU_OP_FACTORIAL, 5, 0, 0, &value) == MX_OK && value == 120);
    if(ok)
        drv_disconnect(&c);
}

/* ---- systest drvbench ---- */

static mx_time_t started;
static uint64_t switches;           // times the driver went to sleep before

static uint64_t driver_switches(void) {
    devmgr_record_t r = { .pid = 0 };
    mx_thread_record_t t = { .voluntary_switches = 0 };
    mx_handle_t system = MX_HANDLE_INVALID, driver = MX_HANDLE_INVALID;
    mx_system_open(&system);
    if(list(0, &r) == MX_OK && mx_process_open(system, r.pid, &driver) == MX_OK)
        mx_object_query(driver, MX_INFO_PROCESS_THREADS, &t, sizeof(t), NULL, NULL);
    mx_handle_close(driver);
    mx_handle_close(system);
    return t.voluntary_switches;
}

static void begin(void) {
    switches = driver_switches();
    started = mx_clock_get_monotonic();
}

static void report(const char *what, int n) {
    uint64_t ns = (mx_clock_get_monotonic() - started) / n;
    uint64_t slept = (driver_switches() - switches) * 100 / n;
    printf("%-42s %7lu ns, the driver woken %lu.%02lu times\n", what, (unsigned long) ns,
           (unsigned long) (slept / 100), (unsigned long) (slept % 100));
}

// For comparison: a process that answers messages of a channel
static int echo_child(void) {
    edu_request_t q;
    edu_reply_t a = { 0 };
    mx_handle_t ch = mx_startup_handle(0);
    while(mx_channel_read_wait(ch, &q, sizeof(q), NULL, 0, MX_TIME_INFINITE, NULL, NULL) == MX_OK)
        mx_channel_write(ch, &a, sizeof(a), NULL, 0);
    return 0;
}

static void bench_channel(const char *self, int n) {
    mx_handle_t ours, theirs, child;
    char *argv[] = { (char *) self, "drvbench", "echo", NULL };
    if(mx_channel_create(0, &ours, &theirs) != MX_OK ||
       mx_process_spawn(self, argv, NULL, &theirs, 1, 0, &child) != MX_OK)
        return;
    edu_request_t q = { 0 };
    edu_reply_t a;
    mx_channel_call_args_t m = { .wr_bytes = &q, .wr_num_bytes = sizeof(q), .rd_bytes = &a, .rd_num_bytes = sizeof(a) };
    mx_channel_call(ours, &m, MX_TIME_INFINITE, NULL, NULL);
    begin();
    for(int i = 0; i < n; i++)
        mx_channel_call(ours, &m, MX_TIME_INFINITE, NULL, NULL);
    report("for comparison: messages of a channel", n);
    mx_handle_close(ours);
    mx_process_wait(child, MX_SEC(5), NULL);
    mx_handle_close(child);
}

int driver_bench(const char *self, const char *mode) {
    if(mode)
        return echo_child();
    drv_conn_t c;
    if(connect_edu(&c) != MX_OK) {
        printf("no " DEVICE "\n");
        return 1;
    }
    enum { N = 20000 };
    begin();
    for(int i = 0; i < N; i++)
        ask(&c, EDU_OP_NOP, 0, 0, 0, NULL);
    report("request and reply, one at a time", N);
    begin();
    for(int i = 0; i < N; i += DEPTH) {
        edu_request_t q = { 0, EDU_OP_NOP, { 0 } };
        edu_reply_t a;
        for(int k = 0; k < DEPTH; k++)
            drv_submit(&c, &q);
        for(int k = 0; k < DEPTH; k++)
            drv_wait(&c, &a, MX_SEC(5));
    }
    report("the same, 8 at a time", N);
    begin();
    for(int i = 0; i < N / 4; i++)
        ask(&c, EDU_OP_INTERRUPT, 0, 0, 0, NULL);
    report("request, device, interrupt, reply", N / 4);
    c.spin = MX_USEC(200);
    begin();
    for(int i = 0; i < N; i++)
        ask(&c, EDU_OP_NOP, 0, 0, 0, NULL);
    report("one at a time, the client polls", N);
    drv_disconnect(&c);
    bench_channel(self, N);
    return 0;
}
