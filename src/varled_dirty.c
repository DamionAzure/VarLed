#include "varled_internal.h"
#include <string.h>

void vl_mark_dirty(VarLed *v, uint16_t addr) {
    atomic_fetch_or_explicit(&v->dirty[addr >> 6], 1ULL << (addr & 63), memory_order_release);
}

int VarLed_SetPublish(VarLed *v, uint16_t addr, int on) {
    if (!v) return VL_ERR_ARGS;
    if (addr >= atomic_load_explicit(&v->hdr->used_count, memory_order_acquire)) return VL_ERR_RANGE;
    VLSlot *s = &v->slots[addr];
    if (on) { atomic_fetch_or_explicit(&s->flags, VL_FLAG_PUBLISH, memory_order_release); if (atomic_load_explicit(&s->seq, memory_order_acquire) != 0) vl_mark_dirty(v, addr); }   /* sync a value it already holds (never-written: nothing yet) */
    else    atomic_fetch_and_explicit(&s->flags, (uint8_t)~VL_FLAG_PUBLISH, memory_order_release);
    return VL_OK;
}

size_t VarLed_DrainDirty(VarLed *v, uint16_t *addrs, size_t max) {
    if (!v || !addrs || !max) return 0;
    size_t n = 0;
    for (size_t w = 0; w < VL_DIRTY_WORDS; w++) {
        if (!atomic_load_explicit(&v->dirty[w], memory_order_relaxed)) continue;
        uint64_t bits = atomic_exchange_explicit(&v->dirty[w], 0, memory_order_acq_rel);
        while (bits) {
            if (n == max) {                       /* out of room: give the rest back */
                atomic_fetch_or_explicit(&v->dirty[w], bits, memory_order_release);
                return n;
            }
            int b = vl_ctz64(bits);
            bits &= bits - 1;
            addrs[n++] = (uint16_t)(w * 64 + (size_t)b);
        }
    }
    return n;
}

int VarLed_GetInfo(VarLed *v, uint16_t addr, VLInfo *out) {
    if (!v || !out) return VL_ERR_ARGS;
    if (addr >= atomic_load_explicit(&v->hdr->used_count, memory_order_acquire)) return VL_ERR_RANGE;
    VLSlot *s = &v->slots[addr];
    memcpy(out->name, s->name, VL_NAME_MAX);
    out->type = s->type;
    out->flags = atomic_load_explicit(&s->flags, memory_order_relaxed);
    out->origin = atomic_load_explicit(&s->origin, memory_order_relaxed);
    return VL_OK;
}
