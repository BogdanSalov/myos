/*
 * edu: driver of QEMU's educational PCI device (docs/specs/edu.rst in QEMU), the
 * example of a driver in user space: registers, an interrupt and DMA straight
 * from and to the client's memory.
 *
 * The device does one thing at a time, so a request that comes meanwhile is
 * refused; libdriver offers it again after the interrupt.
 */

#include <driver.h>
#include "edu.h"

#define REG_ID              0x00    // 0xRRrr00ed
#define REG_FACTORIAL       0x08
#define REG_STATUS          0x20
#define   STATUS_IRQ_FACTORIAL  0x80
#define REG_IRQ_STATUS      0x24
#define   IRQ_FACTORIAL     0x001
#define   IRQ_DMA           0x100
#define   IRQ_ASKED         0x002       // any other bit: ours
#define REG_IRQ_RAISE       0x60
#define REG_IRQ_ACK         0x64
#define REG_DMA_SRC         0x80
#define REG_DMA_DST         0x88
#define REG_DMA_COUNT       0x90
#define REG_DMA_CMD         0x98
#define   DMA_START         0x1
#define   DMA_TO_MEMORY     0x2
#define   DMA_IRQ           0x4

#define DEVICE_BUFFER       0x40000     // of 4096 bytes, an address for its DMA only

typedef struct {
    volatile void *regs;
    drv_client_t *client;           // whose request runs; NULL: idle
    edu_request_t request;
} edu_t;

static mx_status_t start(drv_t *d) {
    edu_t *e = drv_state(d);
    e->regs = drv_map_registers(d, 0, 0);
    if(e->regs == NULL)
        return MX_ERR_NO_MEMORY;
    if((drv_read32(e->regs, REG_ID) & 0xFFFF) != 0x00ED)
        return MX_ERR_NOT_SUPPORTED;
    // The driver before this one may have died in the middle of something
    drv_write32(e->regs, REG_IRQ_ACK, drv_read32(e->regs, REG_IRQ_STATUS));
    drv_write32(e->regs, REG_STATUS, STATUS_IRQ_FACTORIAL);
    mx_status_t st = drv_enable_interrupts(d, 1);
    return st == MX_OK ? mx_device_set_dma(drv_device(d), 1) : st;
}

static void answer(drv_client_t *c, uint32_t id, mx_status_t status, uint64_t value) {
    edu_reply_t r = { id, status, value };
    drv_reply(c, &r);
}

// Starts the half of a copy that goes from (DRV_BUFFER_READ) or to memory
static mx_status_t start_dma(edu_t *e, uint64_t place, uint32_t access) {
    uint64_t addr, len = e->request.arg[2];
    if(len > 4096 || drv_buffer_addr(e->client, place >> 32, (uint32_t) place, len, access, &addr) != len)
        return MX_ERR_INVALID_ARGS;
    int to_memory = access == DRV_BUFFER_WRITE;
    drv_write64(e->regs, REG_DMA_SRC, to_memory ? DEVICE_BUFFER : addr);
    drv_write64(e->regs, REG_DMA_DST, to_memory ? addr : DEVICE_BUFFER);
    drv_write64(e->regs, REG_DMA_COUNT, len);
    drv_write64(e->regs, REG_DMA_CMD, DMA_START | DMA_IRQ | (to_memory ? DMA_TO_MEMORY : 0));
    return MX_OK;
}

static int request(drv_t *d, drv_client_t *c, const void *entry) {
    edu_t *e = drv_state(d);
    const edu_request_t *r = entry;
    if(r->op == EDU_OP_NOP) {
        answer(c, r->id, MX_OK, 0);
        return 1;
    }
    if(e->client)
        return 0;
    e->client = c;
    e->request = *r;
    mx_status_t st = MX_OK;
    if(r->op == EDU_OP_FACTORIAL)
        drv_write32(e->regs, REG_FACTORIAL, (uint32_t) r->arg[0]);
    else if(r->op == EDU_OP_INTERRUPT)
        drv_write32(e->regs, REG_IRQ_RAISE, IRQ_ASKED);
    else if(r->op == EDU_OP_COPY)
        st = start_dma(e, r->arg[0], DRV_BUFFER_READ);
    else
        st = MX_ERR_NOT_SUPPORTED;
    if(st != MX_OK) {
        e->client = NULL;
        answer(c, r->id, st, 0);
    }
    return 1;
}

static void interrupt(drv_t *d, uint32_t index) {
    (void) index;
    edu_t *e = drv_state(d);
    uint32_t came = drv_read32(e->regs, REG_IRQ_STATUS);
    drv_write32(e->regs, REG_IRQ_ACK, came);
    if(e->client == NULL)
        return;
    mx_status_t st = MX_OK;
    uint64_t value = 0;
    if((came & IRQ_FACTORIAL) && e->request.op == EDU_OP_FACTORIAL) {
        value = drv_read32(e->regs, REG_FACTORIAL);
    } else if((came & IRQ_DMA) && e->request.op == EDU_OP_COPY) {
        // Read: now the way back. arg[1] is a place no more when that is done
        if(e->request.arg[1] != UINT64_MAX) {
            st = start_dma(e, e->request.arg[1], DRV_BUFFER_WRITE);
            e->request.arg[1] = UINT64_MAX;
            if(st == MX_OK)
                return;
        }
    } else if(!(came & IRQ_ASKED) || e->request.op != EDU_OP_INTERRUPT) {
        return;                     // of the driver before this one
    }
    drv_client_t *c = e->client;
    e->client = NULL;
    answer(c, e->request.id, st, value);
}

static const drv_ops_t ops = {
    .request_size = sizeof(edu_request_t),
    .reply_size = sizeof(edu_reply_t),
    .dma_max_addr = 0x0FFFFFFF,     // 28 bits
    .start = start,
    .interrupt = interrupt,
    .request = request,
};

int main(void) {
    edu_t edu = { 0 };
    return drv_main(&ops, &edu);
}
