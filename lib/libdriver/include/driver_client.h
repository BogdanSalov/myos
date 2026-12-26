#ifndef DRIVER_CLIENT_H
#define DRIVER_CLIENT_H

#include <driver_ring.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Using a driver in user space: devmgr finds it by the name of its device, then
 * the program and the driver talk directly (driver_ring.h). One thread at a
 * time per connection. MX_ERR_PEER_CLOSED: the driver ended; disconnect and
 * open again (devmgr starts it again).
 */

// --- devmgr (service "devmgr") -------------------------------------------------
#define DEVMGR_SERVICE      "devmgr"
#define DEVMGR_NAME_MAX     24
#define DEVMGR_OP_LIST      1           // value: index -> a record; MX_ERR_NOT_FOUND after the last one
#define DEVMGR_OP_OPEN      2           // name -> a channel to the driver

#define DEVMGR_STARTING     1u
#define DEVMGR_RUNNING      2u
#define DEVMGR_WAITING      3u          // it ended, will be started again
#define DEVMGR_STOPPED      4u          // it ended with 0, or too often

typedef struct devmgr_record {
    char name[DEVMGR_NAME_MAX];         // "edu0": of the driver, for open
    char device[24];                    // "pci/00:04.0"
    char class_name[16];                // what protocol it speaks
    uint32_t state;                     // DEVMGR_*
    int32_t pid;                        // 0: not running
    uint32_t restarts;
    uint32_t reserved;
} devmgr_record_t;

typedef struct devmgr_msg {
    uint32_t op;
    int32_t status;
    uint32_t value;
    uint32_t reserved;
    devmgr_record_t record;             // OPEN: only the name
} devmgr_msg_t;

// One request to devmgr on a channel from mx_svc_connect; out (or NULL): the reply's channel
mx_status_t devmgr_call(mx_handle_t devmgr, devmgr_msg_t *msg, mx_handle_t *out);
// A channel to the driver of the device name; waits up to timeout for a driver
// that is being started again
mx_status_t devmgr_open(const char *name, mx_duration_t timeout, mx_handle_t *out);

// --- A connection ------------------------------------------------------------
typedef struct drv_conn {
    mx_handle_t channel, bell;
    drv_ring_t request, reply;
    void *rings;
    uint64_t rings_size;
    uint32_t in_flight;                 // submitted, no reply taken yet
    int ring_bell;                      // the driver sleeps and was not woken yet
    mx_duration_t spin;                 // look for the reply this long before sleeping (0)
} drv_conn_t;

// depth: requests in flight, a power of 2. channel is the connection's now, also on error
mx_status_t drv_connect(drv_conn_t *c, mx_handle_t channel, uint32_t depth, uint32_t request_size,
                        uint32_t reply_size);
void drv_disconnect(drv_conn_t *c);

// Memory for data, known to the driver as buffer id from now on. attach: a VMO of
// the program (it keeps the handle), used where it is; MX_ERR_OUT_OF_RANGE:
// the device can't reach it. alloc: new memory it can. detach: not while
// requests are in flight (MX_ERR_BUSY)
mx_status_t drv_attach(drv_conn_t *c, uint32_t id, mx_handle_t vmo, uint32_t access);  // DRV_BUFFER_*
mx_status_t drv_alloc(drv_conn_t *c, uint32_t id, uint64_t size, mx_handle_t *vmo);
mx_status_t drv_detach(drv_conn_t *c, uint32_t id);

// Queues a request; several go with one flush. MX_ERR_SHOULD_WAIT: depth are in flight
mx_status_t drv_submit(drv_conn_t *c, const void *request);
void drv_flush(drv_conn_t *c);
// The next reply (the driver may answer out of order: put an id in the entries);
// flushes first, waking the driver and sleeping in one system call
mx_status_t drv_wait(drv_conn_t *c, void *reply, mx_duration_t timeout);
// One request and its reply, with nothing else in flight
mx_status_t drv_call(drv_conn_t *c, const void *request, void *reply, mx_duration_t timeout);

#ifdef __cplusplus
}
#endif

#endif
