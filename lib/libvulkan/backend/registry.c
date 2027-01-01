#include "backend.h"
static const mvk_backend *const backends[] = { &mvk_amd_backend, &mvk_cpu_backend };
size_t mvk_backend_count(void) { return sizeof(backends)/sizeof(backends[0]); }
const mvk_backend *mvk_backend_at(size_t i) {
    if (i >= mvk_backend_count()) return NULL;
    const mvk_backend *b = backends[i];
    if (b->abi != MVK_BACKEND_ABI || b->struct_size < sizeof(*b) ||
        !b->probe || !b->open || !b->close || !b->alloc || !b->release ||
        !b->map || !b->unmap || !b->copy || !b->fill || !b->status) return NULL;
    return b;
}
