#ifndef NET_NETBUF_H
#define NET_NETBUF_H

#include <types.h>
#include <shared/netinet/in.h>

/*
 * Packet buffers (kernel/net/core/netbuf.c), like Linux's sk_buff: one physically
 * contiguous block (a NIC reads and writes it by DMA) with room in front
 * (headroom) so each layer going down pushes its header without copying,
 * and each layer going up pulls its own off.
 *
 *     mem          data              data + len
 *     |  headroom  |   packet bytes  |  tailroom  |  capacity
 *
 * Ownership: a netbuf has one owner. A function documented as "takes nb"
 * always frees it or passes it on, also on errors; the caller must not touch
 * it after the call.
 */
#define NETBUF_HEADROOM     128         // room for every header below the payload
#define NETBUF_RX_SIZE      2048        // receive buffers of the NICs

// Byte order tags (documentation only): values as they are on the wire
typedef uint16_t be16;
typedef uint32_t be32;

struct netdev;

// Where the frame was going (set by the link layer on receive)
enum { PACKET_HOST, PACKET_BROADCAST, PACKET_MULTICAST, PACKET_OTHERHOST };

typedef struct netbuf {
    struct netbuf *next;        // in a netbuf_queue_t
    uint8_t *mem;               // start of the block (HHDM address)
    uint64_t phys;              // its physical address
    size_t capacity;

    uint8_t *data;              // first byte of the packet
    size_t len;

    struct netdev *dev;         // received on / goes out through
    uint16_t protocol;          // ethertype (host order), set on receive
    uint8_t pkt_type;           // PACKET_*
    uint8_t *mac_header;        // set by the layers on receive
    uint8_t *network_header;
    uint8_t *transport_header;
} netbuf_t;

netbuf_t *netbuf_alloc(size_t payload_size, size_t headroom);
void netbuf_free(netbuf_t *nb);
void netbuf_reset(netbuf_t *nb, size_t headroom);

uint8_t *netbuf_put(netbuf_t *nb, size_t bytes);     // grow at the end
uint8_t *netbuf_push(netbuf_t *nb, size_t bytes);    // add a header in front
uint8_t *netbuf_pull(netbuf_t *nb, size_t bytes);    // drop a header in front
int netbuf_trim(netbuf_t *nb, size_t new_len);       // cut the end (padding)

static inline uint64_t netbuf_data_phys(const netbuf_t *nb) {
    return nb->phys + (uint64_t) (nb->data - nb->mem);
}

static inline size_t netbuf_headroom(const netbuf_t *nb) {
    return (size_t) (nb->data - nb->mem);
}

static inline size_t netbuf_tailroom(const netbuf_t *nb) {
    size_t used_end = netbuf_headroom(nb) + nb->len;
    return used_end <= nb->capacity ? nb->capacity - used_end : 0;
}

/*
 * FIFO of netbufs (no lock of its own: the owner's lock guards it)
 */
typedef struct netbuf_queue {
    netbuf_t *head, *tail;
    uint32_t count;
    uint64_t bytes;             // sum of len
} netbuf_queue_t;

#define NETBUF_QUEUE_INIT {0, 0, 0, 0}

void nbq_push(netbuf_queue_t *q, netbuf_t *nb);
netbuf_t *nbq_pop(netbuf_queue_t *q);
void nbq_purge(netbuf_queue_t *q);       // frees everything in it

// Internet checksum (RFC 1071): add the bytes to a running sum, then fold
uint32_t csum_add(uint32_t sum, const void *data, size_t len);
uint16_t csum_fold(uint32_t sum);        // ready to store in a header field
static inline uint16_t net_checksum(const void *data, size_t len) {
    return csum_fold(csum_add(0, data, len));
}

#endif
