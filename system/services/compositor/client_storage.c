/* Stable client storage: windows keep client pointers, so never relocate a
 * live client. Grow in blocks of 16, capped by the native waitset capacity. */
#include <stdlib.h>
#include <string.h>
#include "compositor.h"

#define BLOCKS ((MAX_CLIENTS + INITIAL_CLIENTS - 1) / INITIAL_CLIENTS)
client_t clients[INITIAL_CLIENTS];
static client_t *blocks[BLOCKS] = {clients};
static int capacity = INITIAL_CLIENTS;

int client_capacity(void) { return capacity; }

client_t *client_at(int index) {
    if(index < 0 || index >= capacity) return NULL;
    return &blocks[index / INITIAL_CLIENTS][index % INITIAL_CLIENTS];
}

client_t *client_slot_acquire(int trusted) {
    if(trusted) return clients[0].active ? NULL : &clients[0];
    for(int i=1; i<capacity; i++) {
        client_t *c = client_at(i);
        if(!c->active) return c;
    }
    if(capacity >= MAX_CLIENTS) return NULL;
    int old = capacity;
    int count = MAX_CLIENTS-old < INITIAL_CLIENTS ? MAX_CLIENTS-old : INITIAL_CLIENTS;
    client_t *block = calloc((size_t)count, sizeof(*block));
    if(!block) return NULL;
    blocks[old / INITIAL_CLIENTS] = block;
    capacity += count;
    return block;
}

void client_storage_close(void) {
    for(int i=1; i<BLOCKS; i++) {
        free(blocks[i]);
        blocks[i] = NULL;
    }
    memset(clients, 0, sizeof(clients));
    capacity = INITIAL_CLIENTS;
}
