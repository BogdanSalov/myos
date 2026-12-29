#ifndef OBJECT_INFO_H
#define OBJECT_INFO_H

#ifdef __MYOS_KERNEL__
#include <types.h>
#else
#include <stdint.h>
#endif

/*
 * What the kernel tells about its objects. One call reads all of it:
 *
 *   object_query(h, topic, buf, size, counts)      (libsys mx_object_query)
 *
 * A topic (MX_INFO_*) belongs to one type of object and gives records of one type:
 * one record (*_info_t), or a list (*_record_t). A list fills buf with the records
 * that fit; counts gets how many it wrote and how many there are now. One record in
 * a buffer that is too small is EMSGSIZE. What is about one process is
 * asked of a handle to it (process_open gives one for a pid), what is about the
 * machine of the system object (system_open). READ on the handle, except for
 * MX_INFO_OBJECT; H_INVALID stands for the caller's own process or subject.
 *
 * All of it is a snapshot. /proc shows the same records as text, for programs
 * that were not written for MyOS (kernel/fs/procfs.c).
 *
 * The kernel (kernel/proc/info.c) and libsys share these definitions, there is no copy.
 * The code of a topic has the size of its record in it, so a program built with
 * another layout gets EINVAL instead of wrong fields
 */

#define MX_INFO_TOPIC(n, type)  ((uint32_t) (n) | (uint32_t) sizeof(type) << 16)
#define MX_INFO_RECORD_SIZE(t)  ((uint32_t) (t) >> 16)

/* ---- Any object ---- */

#define MX_INFO_OBJECT          MX_INFO_TOPIC(0x01, mx_object_info_t)

typedef struct mx_object_info {
    uint32_t type;              // MX_OBJ_TYPE_*
    uint32_t rights;            // of this handle
    uint64_t koid;              // the object's id: the same for every handle to it, never reused
    uint32_t signals;           // now
    uint32_t handle_count;      // handles to the object, in every process
} mx_object_info_t;

/* ---- Process ---- */

#define MX_INFO_PROCESS         MX_INFO_TOPIC(0x10, mx_process_info_t)      // stays after its end
// These need a process that lives (EBADFD: it has not started, or it is gone)
#define MX_INFO_PROCESS_STATUS  MX_INFO_TOPIC(0x11, mx_process_record_t)    // one record
#define MX_INFO_PROCESS_THREADS MX_INFO_TOPIC(0x12, mx_thread_record_t)     // a list, the main thread first
#define MX_INFO_PROCESS_HANDLES MX_INFO_TOPIC(0x13, mx_handle_record_t)
#define MX_INFO_PROCESS_MAPS    MX_INFO_TOPIC(0x14, mx_map_record_t)        // by address
#define MX_INFO_PROCESS_FILES   MX_INFO_TOPIC(0x15, mx_file_record_t)       // descriptors
#define MX_INFO_PROCESS_TIMES   MX_INFO_TOPIC(0x16, mx_thread_times_record_t)   // the main thread first
#define MX_INFO_PROCESS_PATH    MX_INFO_TOPIC(0x17, char)   // of its program, no 0 at the end
#define MX_INFO_PROCESS_ARGS    MX_INFO_TOPIC(0x18, char)   // its arguments, a 0 after each

typedef struct mx_process_info {
    int32_t pid;
    uint32_t flags;             // MX_TASK_*
    int32_t status;             // once exited: as waitpid gives it
    uint32_t reserved;
} mx_process_info_t;

// mx_process_record_t.state
#define MX_PROCESS_STOPPED      0u      // it has ended, nobody waited for it yet
#define MX_PROCESS_RUNNING      1u
#define MX_PROCESS_NEW          2u
// flags
#define MX_PROCESS_KERNEL       0x01u   // a kernel thread
#define MX_PROCESS_BACKGROUND   0x02u
#define MX_PROCESS_KILLED       0x04u   // told to end
#define MX_PROCESS_FOREGROUND   0x08u   // reads the keyboard of its terminal
#define MX_TTY_NONE             (-1)
#define MX_TTY_SERIAL           16      // ttyS0; 0-15: pts/N

typedef struct mx_process_record {
    int32_t pid, ppid;          // parent: 1 = init
    int32_t pgid, sid;          // process group; session (0: started by the kernel)
    int32_t tty;                // controlling terminal, MX_TTY_NONE
    int32_t cpu;                // its main thread runs there, or ran last
    uint32_t state;             // MX_PROCESS_*
    uint32_t flags;             // MX_PROCESS_*
    uint32_t threads;           // that haven't exited
    uint32_t active_threads;    // of them running or waiting for a CPU
    uint32_t files, handles;    // open now
    char name[16];
    char cwd[128];
    uint64_t start_ms;          // uptime when it started
    uint64_t cpu_ms, user_ms, sys_ms;   // time spent running: all, in the program, in the kernel
    uint64_t image_kb, stack_kb, heap_kb;
    uint64_t mapped_kb;         // pages present in mmap areas (libraries, malloc'd blocks, shared memory)
    uint64_t kernel_stack_kb;
    // Signals, bit sig - 1: pending (process + main thread), blocked by the
    // main thread, ignored (SIG_IGN), caught (a handler)
    uint64_t sig_pending, sig_blocked, sig_ignored, sig_caught;
    uint64_t subject_koid, subject_badge;
    char subject_name[32];
} mx_process_record_t;

// mx_thread_record_t.state
#define MX_THREAD_RUNNING       0u      // on a CPU now
#define MX_THREAD_READY         1u      // waits for a CPU
#define MX_THREAD_SLEEPING      2u      // blocked (wait says on what)
#define MX_THREAD_EXITED        3u      // ended, not freed yet

typedef struct mx_thread_record {
    int32_t tid;
    uint32_t state;             // MX_THREAD_*
    int32_t cpu;                // the CPU running it, else the one it ran on last
    int32_t reserved;
    int64_t timeout_ms;         // sleeping with a timeout: what is left, else -1
    char wait[16];              // sleeping: what for ("futex", "pipe", "handles", "socket",
                                // "tty", "sleep"..., "wait" when unnamed); else "-"
    uint64_t cpu_ms, user_ms, sys_ms;
    uint64_t voluntary_switches;        // gave the CPU away to sleep
    uint64_t involuntary_switches;      // preempted while ready
    uint64_t start_ms;          // uptime when it was made
    uint64_t stack_kb;          // user stack present now (the main thread's)
    uint64_t sig_pending, sig_blocked;  // bit sig - 1
    uint64_t affinity;          // CPUs 0-63 it may run on
    uint64_t tls;               // its thread pointer (fs base)
} mx_thread_record_t;

typedef struct mx_handle_record {
    int32_t handle;             // its value in that process
    uint32_t type;              // MX_OBJ_TYPE_*
    uint64_t koid;
    uint32_t rights;
    uint32_t signals;           // now
    uint32_t handle_count;      // handles to the object, in every process
    uint32_t reserved;
    uint64_t peer_koid;         // channel: the other end while it has handles; else 0
    char info[48];              // for people, the type's details: "queued=2" (channel), "size=4096
                                // pages=1/1" (VMO), "pid=12 exit=0" (process), "file=tmpfs:3 rw" (fd)
} mx_handle_record_t;

// mx_map_record_t.flags; prot has the bits of PROT_*
#define MX_MAP_SHARED           0x01u
#define MX_MAP_DEVICE           0x02u   // memory of a device

typedef struct mx_map_record {
    uint64_t start, end;
    uint32_t prot, flags;
    uint64_t offset;            // in the file
    uint64_t ino;               // of the file, or the memory object
    char fs[16];                // the file's filesystem; "image", "heap", "stack", "vmo"; "": anonymous
    char path[256];             // of the file, "" if unknown
} mx_map_record_t;

#define MX_FILE_READ            0x01u
#define MX_FILE_WRITE           0x02u

typedef struct mx_file_record {
    int32_t fd;
    uint32_t mode;              // MX_FILE_*
    uint64_t ino;
    char fs[16];
    char path[256];             // it was opened by, "" for pipes, sockets...
} mx_file_record_t;

// What threads sleep for, in classes (the exact reason: wait of mx_thread_record_t)
#define MX_WAIT_OTHER           0u
#define MX_WAIT_LOCK            1u      // a futex of the program, a mutex of the kernel
#define MX_WAIT_DISK            2u
#define MX_WAIT_MESSAGE         3u      // handles and ports: other programs, events
#define MX_WAIT_NETWORK         4u
#define MX_WAIT_INPUT           5u      // terminals, pipes, poll
#define MX_WAIT_TIME            6u      // it wanted to sleep
#define MX_WAIT_CHILD           7u      // the end of a child
#define MX_WAIT_CLASSES         8

// Where the time of a thread went: running + ready + the sleeps = since its start
typedef struct mx_thread_times_record {
    int32_t tid;                // 0: all the threads that have ended
    uint32_t reserved;
    uint64_t user_ns, sys_ns;   // it ran: in the program, in the kernel
    uint64_t ready_ns;          // it could run and waited for a CPU
    uint64_t longest_ready_ns;  // at once
    uint64_t sleep_ns[MX_WAIT_CLASSES];
} mx_thread_times_record_t;

/* ---- Thread, subject, surface, device ---- */

#define MX_INFO_THREAD          MX_INFO_TOPIC(0x20, mx_thread_info_t)
#define MX_INFO_SUBJECT         MX_INFO_TOPIC(0x21, mx_subject_info_t)
#define MX_INFO_SURFACE         MX_INFO_TOPIC(0x22, mx_surface_info_t)
#define MX_INFO_DEVICE          MX_INFO_TOPIC(0x23, mx_device_info_t)

typedef struct mx_thread_info {
    int32_t tid;
    int32_t pid;                // its process
    uint32_t flags;             // MX_TASK_*
    uint32_t reserved;
} mx_thread_info_t;

typedef struct mx_subject_info {
    uint64_t koid;
    uint64_t parent_koid;       // 0: the system subject
    uint64_t badge;
    uint32_t privs;
    uint32_t num_rules;
    char name[32];
} mx_subject_info_t;

typedef struct mx_surface_info {
    uint32_t width;
    uint32_t height;
    uint32_t stride;            // bytes per row
    uint32_t format;            // MX_SURFACE_FORMAT_*
    uint64_t vmo_koid;
    uint64_t size;              // stride * height
} mx_surface_info_t;

#define MX_RESOURCE_NONE        0u
#define MX_RESOURCE_MMIO        1u      // registers in memory: device_get_mmio
#define MX_RESOURCE_IO          2u      // I/O ports: device_io_read, device_io_write
#define MX_RESOURCE_PREFETCH    1u      // flags: may be mapped write combining

typedef struct mx_resource {
    uint64_t addr;              // its place in the first page of the mapping: addr & 4095
    uint64_t size;
    uint32_t type;              // MX_RESOURCE_*
    uint32_t flags;
} mx_resource_t;

typedef struct mx_pci_id {
    uint16_t segment;
    uint8_t bus, dev, func;
    uint8_t class_code, subclass, progif, revision;
    uint8_t reserved;
    uint16_t vendor, device;
    uint16_t subsys_vendor, subsys_id;
    uint16_t config_size;       // bytes: 256, or 4096 (PCI Express)
} mx_pci_id_t;

#define MX_BUS_PCI              1u      // resource i is BAR i

#define MX_DEVICE_CAN_RESET     1u      // device_reset works
#define MX_DEVICE_TAKEN         2u      // it has a driver (driver)
#define MX_DEVICE_RESOURCES     8u

typedef struct mx_device_info {
    uint32_t bus;               // MX_BUS_*
    uint32_t flags;             // MX_DEVICE_*
    uint32_t interrupts;        // how many device_get_interrupt can give (0: poll it)
    uint32_t reserved;
    char name[24];              // its place: "pci/00:04.0"
    char driver[16];            // of the kernel, "user" for a driver in user space, or ""
    mx_resource_t resource[MX_DEVICE_RESOURCES];
    union {                     // what identifies it on its bus
        mx_pci_id_t pci;
        uint8_t space[64];
    };
} mx_device_info_t;

/* ---- The system object ---- */

#define MX_INFO_SYSTEM          MX_INFO_TOPIC(0x40, mx_system_info_t)
#define MX_INFO_MEMORY          MX_INFO_TOPIC(0x41, mx_memory_info_t)
#define MX_INFO_MEMORY_MAP      MX_INFO_TOPIC(0x42, mx_memory_region_record_t)  // from the firmware
#define MX_INFO_DISPLAY         MX_INFO_TOPIC(0x43, mx_display_info_t)
#define MX_INFO_CPUS            MX_INFO_TOPIC(0x44, mx_cpu_record_t)
#define MX_INFO_TIMER           MX_INFO_TOPIC(0x45, mx_timer_info_t)
#define MX_INFO_INTERRUPTS      MX_INFO_TOPIC(0x46, mx_interrupt_record_t)      // the vectors in use
#define MX_INFO_INTERRUPT_COUNTS MX_INFO_TOPIC(0x47, mx_interrupt_count_record_t)   // by vector, then CPU; not 0
#define MX_INFO_RANDOM          MX_INFO_TOPIC(0x48, mx_random_info_t)
#define MX_INFO_PROCESSES       MX_INFO_TOPIC(0x49, mx_process_record_t)        // every process, the oldest first
#define MX_INFO_OBJECTS         MX_INFO_TOPIC(0x4A, mx_object_record_t)         // every live object, the oldest first
#define MX_INFO_OBJECT_STATS    MX_INFO_TOPIC(0x4B, mx_object_stats_t)
#define MX_INFO_MOUNTS          MX_INFO_TOPIC(0x4C, mx_mount_record_t)
#define MX_INFO_DISKS           MX_INFO_TOPIC(0x4D, mx_disk_record_t)
#define MX_INFO_DISK_CACHE      MX_INFO_TOPIC(0x4E, mx_disk_cache_info_t)
#define MX_INFO_DEVICES         MX_INFO_TOPIC(0x4F, mx_device_info_t)           // record i: device_open(i)
#define MX_INFO_USB_DEVICES     MX_INFO_TOPIC(0x50, mx_usb_device_record_t)
#define MX_INFO_FIRMWARE_TABLES MX_INFO_TOPIC(0x51, mx_firmware_table_record_t) // ACPI; contents: /dev/acpi
#define MX_INFO_LOG             MX_INFO_TOPIC(0x52, char)   // the kernel log: "<level>[seconds] message" lines
#define MX_INFO_DRIVER_STATE    MX_INFO_TOPIC(0x53, mx_property_record_t)       // what the drivers tell
#define MX_INFO_WAITS           MX_INFO_TOPIC(0x54, mx_wait_record_t)           // every sleeping thread
#define MX_INFO_WAIT_OBJECTS    MX_INFO_TOPIC(0x55, mx_wait_object_record_t)    // the objects they wait for
#define MX_INFO_POWER_SUPPLIES  MX_INFO_TOPIC(0x57, mx_power_supply_record_t)
#define MX_POWER_UNKNOWN 0xffffffffu
#define MX_POWER_BATTERY 1u
#define MX_POWER_ADAPTER 2u
#define MX_POWER_PRESENT 1u
#define MX_POWER_VALID 2u
#define MX_POWER_CHARGING 4u
#define MX_POWER_DISCHARGING 8u
#define MX_POWER_CRITICAL 16u
#define MX_POWER_ONLINE 32u
#define MX_POWER_STALE 64u
/* Unit: 0 = mWh/mW, 1 = mAh/mA, UNKNOWN if firmware did not report it. */
typedef struct mx_power_supply_record {
    char path[96];
    uint32_t kind, flags, unit, design_capacity, full_capacity;
    uint32_t remaining, rate, voltage_mv, cycles;
    uint32_t reserved;
} mx_power_supply_record_t;

#define MX_INFO_LATENCY         MX_INFO_TOPIC(0x56, mx_latency_record_t)

typedef struct mx_system_info {
    char version[64];
    uint64_t uptime_ms;
    uint64_t idle_ms;           // time the CPUs spent waiting
    uint32_t cpus;              // that run
    uint32_t page_size;
    uint32_t processes, threads;
    uint32_t load[3];           // threads that run or want to, in 1/1000: the mean of 1, 5, 15 minutes
    int32_t last_pid;           // the newest process or thread
    uint64_t boot_time;         // seconds since 1970
} mx_system_info_t;

typedef struct mx_memory_info {
    uint64_t installed_kb;      // RAM reported by the firmware
    uint64_t total_kb;          // RAM managed by the kernel (first 4GB)
    uint64_t free_kb;
    uint64_t kernel_area_kb;    // reserved for the kernel (first 8MB)
    uint64_t kernel_image_kb;
    uint64_t kernel_heap_kb;
    uint64_t kernel_heap_used_kb;
    uint64_t framebuffer_kb;
    uint64_t page_cache_kb;
} mx_memory_info_t;

typedef struct mx_memory_region_record {
    uint64_t base;
    uint64_t length;
    uint32_t type;              // 1 usable, 2 reserved, 3 ACPI, 4 ACPI NVS, 5 bad
    uint32_t reserved;
} mx_memory_region_record_t;

typedef struct mx_display_info {
    uint32_t width, height;     // pixels, 0: no screen
    uint32_t bpp;
    uint32_t pitch;             // bytes per row
    uint32_t scale;             // of the kernel's console
    uint32_t reserved;
    uint64_t address;           // physical
    uint64_t size;              // bytes
} mx_display_info_t;

// mx_cpu_record_t.flags
#define MX_CPU_ONLINE           0x01u   // started
#define MX_CPU_SCHEDULING       0x02u   // runs threads
// tsc_sync
#define MX_TSC_NOT_MEASURED     0u      // the boot CPU, or the only one
#define MX_TSC_IN_STEP          1u
#define MX_TSC_ADJUSTED         2u      // moved into step
#define MX_TSC_FAILED           3u      // not in step: not used as the clock

typedef struct mx_cpu_record {
    uint32_t id;
    uint32_t flags;             // MX_CPU_*
    uint32_t apic_id, x2apic_id;
    uint32_t package_id, core_id, smt_id;
    uint32_t smt_threads;       // started CPUs in the same core (2: hyper-threading)
    char running[16];           // the process it runs, "" when idle
    uint32_t queued;            // ready threads waiting for it
    uint32_t load;
    uint64_t switches, wakeups;
    uint64_t pulled, pushed;    // threads taken from another CPU's queue, sent to another CPU
    uint64_t idle_ms, user_ms, sys_ms;
    uint64_t interrupts, timer_interrupts;
    uint64_t next_event_us;     // the timer fires in, 0: not set
    int32_t preempt_count, locks_held;
    uint32_t tsc_sync;          // MX_TSC_*
    uint32_t reserved;
    int64_t tsc_adjusted, tsc_skew;     // cycles
    uint64_t tsc_round_trip;            // of the measurement
} mx_cpu_record_t;

// mx_timer_info_t.flags
#define MX_TIMER_TSC_INVARIANT  0x01u   // the same rate in every power state
#define MX_TIMER_TSC_DEADLINE   0x02u   // the local APIC timer can take a TSC value
#define MX_TIMER_TSC_IN_STEP    0x04u   // on every CPU
#define MX_TIMER_TSC_ADJUST     0x08u   // tsc_adjust is there
#define MX_TIMER_HPET_64BIT     0x10u
#define MX_TIMER_NMI_PERIODIC   0x20u   // the comparator of the watchdog
#define MX_TIMER_LOCAL_APIC     0x40u
#define MX_TIMER_IPI_OK         0x80u   // the CPUs can interrupt each other (self test)
#define MX_TIMER_WATCHDOG       0x100u  // on

typedef struct mx_timer_info {
    char clock_source[16];      // "tsc", "hpet"...
    char event_timer[32];       // what interrupts the CPUs
    char tsc_from[24];          // how its frequency was measured
    uint32_t flags;             // MX_TIMER_*
    uint32_t resolution_ns;
    uint64_t clock_hz;
    uint64_t monotonic_ns, realtime_ns;
    uint64_t tsc_hz;
    int64_t tsc_adjust;
    uint64_t lapic_hz;          // 0: not used
    uint64_t hpet_hz;           // 0: no HPET
    uint32_t hpet_comparators, hpet_vendor;
    int32_t nmi_comparator;     // of the watchdog, -1: none
    uint32_t nmi_gsi;
    uint32_t pm_timer_port;     // 0: none
    uint32_t pm_timer_bits;
    uint64_t nmis;
} mx_timer_info_t;

typedef struct mx_interrupt_record {
    uint32_t vector;
    int32_t target_cpu;         // a device interrupt: the CPU it is sent to now, else -1
    char name[32];
    uint64_t count;             // on all CPUs
} mx_interrupt_record_t;

typedef struct mx_interrupt_count_record {
    uint32_t vector;
    uint32_t cpu;               // that took them
    uint64_t count;
} mx_interrupt_count_record_t;

// mx_random_info_t.flags
#define MX_RANDOM_READY         0x01u
#define MX_RANDOM_RDSEED        0x02u
#define MX_RANDOM_RDRAND        0x04u
#define MX_RANDOM_CPU_TRUSTED   0x08u   // what the CPU gives counts as entropy

typedef struct mx_random_info {
    uint32_t flags;             // MX_RANDOM_*
    uint32_t pool_bits, pool_size_bits;
    uint32_t reserved;
    char ready_by[24];          // the source that made it ready
    uint64_t ready_ms;          // uptime then
    uint64_t cpu_words;         // from RDSEED, RDRAND at boot
    uint64_t jitter_samples, jitter_bits;
    uint64_t interrupt_dumps, input_events, device_bytes, user_bytes;
    uint64_t reseeds, extractions;
    uint64_t reseeded_ago_ms;
} mx_random_info_t;

// One live kernel object (with or without handles: in flight in a channel
// message, or only held by the kernel)
typedef struct mx_object_record {
    uint64_t koid;
    uint32_t type;
    uint32_t signals;           // the stored state (an fd object's poll state is not in it)
    uint32_t ref_count;         // kernel references (each handle holds one)
    uint32_t handle_count;
    uint64_t peer_koid;         // as in mx_handle_record_t
    char info[48];
} mx_object_record_t;

#define MX_OBJ_TYPE_COUNT       17      // MX_OBJ_TYPE_* are below this

typedef struct mx_object_stats {
    uint32_t live[MX_OBJ_TYPE_COUNT];       // by type: objects alive now
    uint32_t total;                         // all alive
    uint64_t created[MX_OBJ_TYPE_COUNT];    // since boot
} mx_object_stats_t;

#define MX_MOUNT_READ_ONLY      1u

typedef struct mx_mount_record {
    char source[16];            // "sda2", "tmpfs"
    char type[16];              // "fat32", "ext4"
    uint32_t flags;             // MX_MOUNT_*
    uint32_t reserved;
    char path[256];             // "/", "/mnt/usb0"
} mx_mount_record_t;

typedef struct mx_disk_record {
    char name[16];              // "sda": /dev/sda
    char driver[16];
    char filesystem[16];        // the FAT it holds, mounted ("fat32*": in a partition), or ""
    char model[48];
    uint64_t size;              // bytes, 0: unknown
    uint32_t sector_size;       // of the hardware
    uint32_t reserved;
} mx_disk_record_t;

typedef struct mx_disk_cache_info {
    uint32_t sectors, used;
    uint64_t hits, misses;
    uint64_t reads, writes;     // requests to the drivers
} mx_disk_cache_info_t;

#define MX_USB_INTERFACES       8

typedef struct mx_usb_device_record {
    char name[16];              // "1-3": controller-port
    char manufacturer[48], product[48];
    char speed[24];
    char driver[16];            // or ""
    uint16_t vendor_id, product_id;
    uint16_t usb_version;       // BCD: 0x0210
    uint16_t interfaces;        // how many of interface are used
    struct {
        uint8_t class_code, subclass, protocol, reserved;
    } interface[MX_USB_INTERFACES];
} mx_usb_device_record_t;

// mx_property_record_t.kind
#define MX_PROPERTY_NUMBER      0u
#define MX_PROPERTY_HEX         1u      // a register, a vector
#define MX_PROPERTY_FLAG        2u      // value: 0 no, 1 yes
#define MX_PROPERTY_TEXT        3u

// One thing a driver tells about its device. New ones come without a change here: a
// program shows them all, or looks for the names it knows
typedef struct mx_property_record {
    char device[24];            // "pci/00:04.0" (name of mx_device_info_t), "usb/1-3"
    char part[16];              // of the device: "port 1", "queue 0", "sda"; "": all of it
    char name[24];              // "interrupts", "link"
    uint32_t kind;              // MX_PROPERTY_*
    uint32_t reserved;
    uint64_t value;
    char text[48];              // MX_PROPERTY_TEXT
} mx_property_record_t;

#define MX_WAIT_FRAMES          14

typedef struct mx_wait_record {
    int32_t pid, tid;
    char name[16];              // of the process
    char what[16];              // as wait of mx_thread_record_t
    int32_t owner_tid;          // a mutex of the kernel: the thread that has it now, else 0
    uint32_t objects;           // how many it waits for (MX_INFO_WAIT_OBJECTS)
    int64_t timeout_ms;         // what is left, -1: none
    uint64_t asleep_ms;
    uint64_t address;           // futex of the process alone: its address; shared memory: 0
    char stack[MX_WAIT_FRAMES][32]; // the functions of the kernel it sleeps in, the innermost first
} mx_wait_record_t;

typedef struct mx_wait_object_record {
    int32_t tid;                // waits for
    uint32_t signals;           // one of these signals of
    uint64_t koid;
    uint32_t type;              // MX_OBJ_TYPE_*
    uint32_t reserved;
} mx_wait_object_record_t;

// mx_latency_record_t.kind
#define MX_LATENCY_WAKEUP       0u      // from the end of a sleep until the thread runs
#define MX_LATENCY_INTERRUPT    1u      // in the handler of a device's interrupt
#define MX_LATENCY_DISK_READ    2u      // a request to a disk
#define MX_LATENCY_DISK_WRITE   3u
#define MX_LATENCY_BUCKETS      32

typedef struct mx_latency_record {
    uint32_t kind;              // MX_LATENCY_*
    int32_t worst_tid;          // the thread that ran then (WAKEUP: that waited)
    char name[16];              // the disk
    uint64_t count, total_ns;
    uint64_t worst_ns, worst_at_ms;     // uptime when it happened
    uint64_t worst_what;        // the vector, the sector
    uint64_t bucket[MX_LATENCY_BUCKETS];    // i: 2^i ns and more, less than 2^(i+1) (the last: all above)
} mx_latency_record_t;

typedef struct mx_firmware_table_record {
    char name[8];               // signature, numbered if repeated: SSDT, SSDT2; /dev/acpi/<name>
    uint64_t address;           // physical
    uint32_t length;
    uint32_t checksum_ok;
} mx_firmware_table_record_t;

#endif
