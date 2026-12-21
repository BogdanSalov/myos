/*
 * Packet buffers and the Internet checksum
 */
#include <net/netbuf.h>
#include <mm/memory.h>
#include <shared/string.h>
#include <mm/object_cache.h>

OBJECT_CACHE(netbuf_cache, netbuf_t);

/**
 * A buffer for payload_size bytes after headroom bytes. Whole pages from the
 * physical allocator (contiguous: a NIC sees physical addresses), the
 * header from the kernel heap. Any context (both allocators use irqsave locks)
 */
netbuf_t *netbuf_alloc(size_t payload_size, size_t headroom) {
    size_t total = headroom + payload_size;
    if(total == 0)
        total = 1;
    size_t pages = (total + PAGE_SIZE - 1) / PAGE_SIZE;
    void *phys = pages == 1 ? pmm_malloc() : pmm_malloc_contiguous((uint32_t) pages);
    if(phys == NULL)
        return NULL;
    netbuf_t *nb = object_alloc(&netbuf_cache);
    if(nb == NULL) {
        for(size_t i = 0; i < pages; i++)
            pmm_free((void *) ((uint64_t) phys + i * PAGE_SIZE));
        return NULL;
    }
    memset(nb, 0, sizeof(*nb));
    nb->phys = (uint64_t) phys;
    nb->mem = (uint8_t *) PHYS_TO_VIRT(phys);
    nb->capacity = pages * PAGE_SIZE;
    netbuf_reset(nb, headroom);
    return nb;
}

void netbuf_free(netbuf_t *nb) {
    if(nb == NULL)
        return;
    size_t pages = (nb->capacity + PAGE_SIZE - 1) / PAGE_SIZE;
    for(size_t i = 0; i < pages; i++)
        pmm_free((void *) (nb->phys + i * PAGE_SIZE));
    object_free(&netbuf_cache, nb);
}

void netbuf_reset(netbuf_t *nb, size_t headroom) {
    if(headroom >= nb->capacity)
        headroom = 0;
    nb->data = nb->mem + headroom;
    nb->len = 0;
    nb->mac_header = nb->network_header = nb->transport_header = NULL;
}

uint8_t *netbuf_put(netbuf_t *nb, size_t bytes) {
    if(bytes > netbuf_tailroom(nb))
        return NULL;
    uint8_t *p = nb->data + nb->len;
    nb->len += bytes;
    return p;
}

uint8_t *netbuf_push(netbuf_t *nb, size_t bytes) {
    if(bytes > netbuf_headroom(nb))
        return NULL;
    nb->data -= bytes;
    nb->len += bytes;
    return nb->data;
}

uint8_t *netbuf_pull(netbuf_t *nb, size_t bytes) {
    if(bytes > nb->len)
        return NULL;
    nb->data += bytes;
    nb->len -= bytes;
    return nb->data;
}

int netbuf_trim(netbuf_t *nb, size_t new_len) {
    if(new_len >= nb->len)
        return -1;
    nb->len = new_len;
    return 0;
}

void nbq_push(netbuf_queue_t *q, netbuf_t *nb) {
    nb->next = NULL;
    if(q->tail)
        q->tail->next = nb;
    else
        q->head = nb;
    q->tail = nb;
    q->count++;
    q->bytes += nb->len;
}

netbuf_t *nbq_pop(netbuf_queue_t *q) {
    netbuf_t *nb = q->head;
    if(nb == NULL)
        return NULL;
    q->head = nb->next;
    if(q->head == NULL)
        q->tail = NULL;
    q->count--;
    q->bytes -= nb->len;
    nb->next = NULL;
    return nb;
}

void nbq_purge(netbuf_queue_t *q) {
    netbuf_t *nb;
    while((nb = nbq_pop(q)))
        netbuf_free(nb);
}

uint32_t csum_add(uint32_t sum, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *) data;
    while(len > 1) {
        sum += (uint32_t) ((p[0] << 8) | p[1]);
        p += 2;
        len -= 2;
    }
    if(len == 1)
        sum += (uint32_t) (p[0] << 8);
    while(sum >> 16)
        sum = (sum & 0xFFFFU) + (sum >> 16);
    return sum;
}

uint16_t csum_fold(uint32_t sum) {
    while(sum >> 16)
        sum = (sum & 0xFFFFU) + (sum >> 16);
    return htons((uint16_t) ~sum);
}
