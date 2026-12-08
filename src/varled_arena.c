#include "varled_internal.h"
#include <string.h>
#include <stdlib.h>

/* Chunk = 64 B: link (u32 index, 0 = end) + 15 payload words. Payload is moved
 * with relaxed atomic word accesses so readers racing a recycled chunk are
 * defined behaviour (their seqlock re-check discards the garbage). */
typedef struct {
    _Atomic uint32_t next;
    _Atomic uint32_t w[VL_CHUNK_PAYLOAD / 4];
} VLChunk;
_Static_assert(sizeof(VLChunk) == VL_CHUNK_SIZE, "chunk is 64 bytes");

static inline VLChunk *chunk(VarLed *v, uint32_t idx) {
    return (VLChunk *)(v->arena + (size_t)idx * VL_CHUNK_SIZE);
}
static inline uint64_t nchunks(uint32_t len) { return ((uint64_t)len + VL_CHUNK_PAYLOAD - 1) / VL_CHUNK_PAYLOAD; }  /* 64-bit: no wrap near UINT32_MAX */

static int pop_free(VarLed *v, uint32_t *out) {
    uint64_t old = atomic_load_explicit(&v->hdr->free_head, memory_order_acquire);
    for (;;) {
        uint32_t i = (uint32_t)old;
        if (i == 0) return 0;
        uint32_t nx = atomic_load_explicit(&chunk(v, i)->next, memory_order_relaxed);
        uint64_t nw = ((uint64_t)((uint32_t)(old >> 32) + 1) << 32) | nx;
        if (atomic_compare_exchange_weak_explicit(&v->hdr->free_head, &old, nw,
                memory_order_acq_rel, memory_order_acquire)) { *out = i; return 1; }
    }
}

static void push_free(VarLed *v, uint32_t idx) {
    uint64_t old = atomic_load_explicit(&v->hdr->free_head, memory_order_relaxed);
    for (;;) {
        atomic_store_explicit(&chunk(v, idx)->next, (uint32_t)old, memory_order_relaxed);
        uint64_t nw = ((uint64_t)((uint32_t)(old >> 32) + 1) << 32) | idx;
        if (atomic_compare_exchange_weak_explicit(&v->hdr->free_head, &old, nw,
                memory_order_release, memory_order_relaxed)) return;
    }
}

static int alloc_one(VarLed *v, uint32_t *out) {
    if (pop_free(v, out)) return VL_OK;
    uint64_t h = atomic_load_explicit(&v->hdr->arena_hwm, memory_order_relaxed);
    for (;;) {
        if (h >= v->hdr->arena_chunks) return VL_ERR_ARENA_FULL;
        if (atomic_compare_exchange_weak_explicit(&v->hdr->arena_hwm, &h, h + 1,
                memory_order_acq_rel, memory_order_relaxed)) { *out = (uint32_t)h; return VL_OK; }
    }
}

int vl_arena_alloc_chain(VarLed *v, const void *data, uint32_t len, uint32_t *head) {
    if (!v || !head || (len && !data)) return VL_ERR_ARGS;
    *head = 0;
    uint64_t n = nchunks(len);
    if (n > v->hdr->arena_chunks - 1) return VL_ERR_ARENA_FULL;   /* can never fit: fail before allocating */
    uint32_t prev = 0, done = 0;
    const uint8_t *src = data;
    for (uint64_t i = 0; i < n; i++) {
        uint32_t idx;
        if (alloc_one(v, &idx) != VL_OK) {
            if (done) vl_arena_free_chain(v, *head, done * VL_CHUNK_PAYLOAD);
            *head = 0;
            return VL_ERR_ARENA_FULL;
        }
        uint32_t take = len - (uint32_t)(i * VL_CHUNK_PAYLOAD);
        if (take > VL_CHUNK_PAYLOAD) take = VL_CHUNK_PAYLOAD;
        uint32_t words[VL_CHUNK_PAYLOAD / 4] = {0};
        memcpy(words, src + (size_t)i * VL_CHUNK_PAYLOAD, take);
        VLChunk *c = chunk(v, idx);
        for (int k = 0; k < VL_CHUNK_PAYLOAD / 4; k++) atomic_store_explicit(&c->w[k], words[k], memory_order_relaxed);
        atomic_store_explicit(&c->next, 0, memory_order_relaxed);
        if (prev) atomic_store_explicit(&chunk(v, prev)->next, idx, memory_order_relaxed);
        else *head = idx;
        prev = idx; done++;
    }
    atomic_thread_fence(memory_order_release);
    return VL_OK;
}

int vl_arena_read_chain(VarLed *v, uint32_t head, uint32_t len, void *out) {
    if (!v || (len && !out)) return VL_ERR_ARGS;
    uint64_t n = nchunks(len);
    uint32_t idx = head;
    uint8_t *dst = out;
    atomic_thread_fence(memory_order_acquire);
    for (uint64_t i = 0; i < n; i++) {
        uint64_t hwm = atomic_load_explicit(&v->hdr->arena_hwm, memory_order_acquire);
        if (idx == 0 || idx >= hwm || idx >= v->hdr->arena_chunks) return VL_ERR_TORN;
        VLChunk *c = chunk(v, idx);
        uint32_t words[VL_CHUNK_PAYLOAD / 4];
        for (int k = 0; k < VL_CHUNK_PAYLOAD / 4; k++) words[k] = atomic_load_explicit(&c->w[k], memory_order_relaxed);
        uint32_t take = len - (uint32_t)(i * VL_CHUNK_PAYLOAD);
        if (take > VL_CHUNK_PAYLOAD) take = VL_CHUNK_PAYLOAD;
        memcpy(dst + (size_t)i * VL_CHUNK_PAYLOAD, words, take);
        idx = atomic_load_explicit(&c->next, memory_order_relaxed);
    }
    return VL_OK;
}

void vl_arena_free_chain(VarLed *v, uint32_t head, uint32_t len) {
    uint64_t n = nchunks(len);
    uint32_t idx = head;
    for (uint64_t i = 0; i < n && idx && idx < v->hdr->arena_chunks; i++) {
        uint32_t nx = atomic_load_explicit(&chunk(v, idx)->next, memory_order_relaxed);
        push_free(v, idx);
        idx = nx;
    }
}

/* Mark-and-sweep. Caller guarantees nobody else touches the arena (sole attacher, registry lock, state
 * RECLAIM). Marks every chunk reachable from a variable's value chain or a name-table entry, then
 * rebuilds the free list from everything below the high-water mark that is not marked: that also
 * returns chunks leaked by dead writers and repairs a free list a dying process left half-updated.
 * Slots a dead writer left torn (odd seq or TORN) can hold a mismatched head/len pair, so they are
 * emptied (head = len = 0); the slot stays TORN until its next write, so nothing is served from it
 * and a later write cannot free a bogus chain. */
int vl_arena_reclaim(VarLed *v, uint64_t *freed) {
    if (!v) return VL_ERR_ARGS;
    VLHeader *h = v->hdr;
    uint64_t hwm = atomic_load(&h->arena_hwm);
    if (hwm > h->arena_chunks) hwm = h->arena_chunks;
    if (hwm <= 1) { if (freed) *freed = 0; return VL_OK; }
    uint8_t *mark = calloc((size_t)(hwm / 8 + 1), 1);
    if (!mark) return VL_ERR_MAP;
#define VL_MARKED(i) (mark[(i) >> 3] & (1u << ((i) & 7)))
#define VL_SETMARK(i) (mark[(i) >> 3] |= (uint8_t)(1u << ((i) & 7)))
    uint32_t used = atomic_load(&h->used_count);
    for (uint32_t a = 0; a < used; a++) {
        VLSlot *s = &v->slots[a];
        if (s->type != VL_BYTES && s->type != VL_STRING) continue;
        if ((atomic_load(&s->seq) & 1) || (atomic_load(&s->flags) & VL_FLAG_TORN)) {
            atomic_store(&s->head, 0); atomic_store(&s->len, 0);
            continue;
        }
        uint64_t n = nchunks(atomic_load(&s->len));
        uint32_t idx = atomic_load(&s->head);
        for (uint64_t i = 0; i < n && idx && idx < hwm && !VL_MARKED(idx); i++) {
            VL_SETMARK(idx); idx = atomic_load(&chunk(v, idx)->next);
        }
    }
    for (uint32_t b = 0; b < VL_NAME_BUCKETS; b++) {
        VLNameEnt *e = &v->names[b];
        uint32_t idx = atomic_load(&e->head);
        if (!idx) continue;
        for (uint64_t i = 0, n = nchunks(e->len); i < n && idx && idx < hwm && !VL_MARKED(idx); i++) {
            VL_SETMARK(idx); idx = atomic_load(&chunk(v, idx)->next);
        }
    }
    uint64_t oldfree = 0;                         /* chunks that were already on the free list */
    { uint32_t i = (uint32_t)atomic_load(&h->free_head);
      while (i && i < hwm && oldfree <= hwm) { oldfree++; i = atomic_load(&chunk(v, i)->next); } }
    uint32_t head = 0; uint64_t nfree = 0;
    for (uint64_t i = hwm - 1; i >= 1; i--) {
        if (VL_MARKED(i)) continue;
        atomic_store(&chunk(v, (uint32_t)i)->next, head); head = (uint32_t)i; nfree++;
    }
    uint64_t old = atomic_load(&h->free_head);
    atomic_store(&h->free_head, ((uint64_t)((uint32_t)(old >> 32) + 1) << 32) | head);
    free(mark);
#undef VL_MARKED
#undef VL_SETMARK
    if (freed) *freed = nfree > oldfree ? nfree - oldfree : 0;
    return VL_OK;
}
