/* Shared-memory atomics: lock-free for every width VarLed uses, and every atomic in a real mapped
 * region sits at a naturally aligned address. (The compile-time side is _Static_assert in
 * varled_internal.h; this checks the live addresses and the runtime answer.) */
#include "vl_test.h"
#include "varled_internal.h"
#include <stdatomic.h>
#include <string.h>
#define ALIGNED(p, n) ((((uintptr_t)(const void *)(p)) % (n)) == 0)
int main(void) {
    _Atomic uint8_t a8; _Atomic uint16_t a16; _Atomic uint32_t a32; _Atomic uint64_t a64;
    CHECK(atomic_is_lock_free(&a8) && atomic_is_lock_free(&a16) && atomic_is_lock_free(&a32) && atomic_is_lock_free(&a64));

    const char *nm = "atomicsreg"; VarLed_Destroy(nm);
    VarLed *v; CHECK(VarLed_Create(nm, 1 << 20, &v) == VL_OK);
    VLHeader *h = v->hdr;
    CHECK(ALIGNED(h, 64) && ALIGNED(v->slots, 64) && ALIGNED(v->dirty, 64) && ALIGNED(v->names, 64) && ALIGNED(v->arena, 64));
    CHECK(ALIGNED(&h->magic, 8) && ALIGNED(&h->idle_ttl_ms, 4) && ALIGNED(&h->state, 4) &&
          ALIGNED(&h->used_count, 4) && ALIGNED(&h->attach_counter, 4) && ALIGNED(&h->change_seq, 8) &&
          ALIGNED(&h->recoveries, 8) && ALIGNED(&h->arena_hwm, 8) && ALIGNED(&h->free_head, 8) &&
          ALIGNED(&h->snapshot_owner, 8) && ALIGNED(&h->reg_owner, 8) && ALIGNED(&h->expires_at_ms, 8) &&
          ALIGNED(&h->needs_reclaim, 4) && ALIGNED(&h->attachers[0], 8) && ALIGNED(&h->attachers[VL_MAX_ATTACH - 1], 8));
    int bad = 0;                                  /* every slot's atomics, first/middle/last/random */
    for (uint32_t i = 0; i < VL_ADDR_COUNT; i += (i < 64 ? 1 : 977)) {
        VLSlot *s = &v->slots[i];
        if (!ALIGNED(&s->seq, 8) || !ALIGNED(&s->inl, 8) || !ALIGNED(&s->len, 4) || !ALIGNED(&s->head, 4) ||
            !ALIGNED(&s->origin, 2) || !ALIGNED(s, 64)) bad++;
    }
    VLSlot *last = &v->slots[VL_ADDR_COUNT - 1];
    if (!ALIGNED(&last->seq, 8) || !ALIGNED(&last->inl, 8)) bad++;
    CHECK(bad == 0);
    CHECK(ALIGNED(&v->dirty[0], 8) && ALIGNED(&v->dirty[VL_DIRTY_WORDS - 1], 8));
    CHECK(ALIGNED(&v->names[0].head, 4) && ALIGNED(&v->names[VL_NAME_BUCKETS - 1].head, 4));
    VarLed_Destroy(nm);
    VL_DONE();
}
