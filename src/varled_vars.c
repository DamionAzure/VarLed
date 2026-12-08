#include "varled_internal.h"
#include <string.h>
#include <stdlib.h>
#include "varled_os.h"

static inline void cpu_relax(void) { vl_yield(); }

/* A writer that holds an odd seq longer than this is presumed dead. */
#define VL_RECOVER_MS 50

#define mono_ms vl_now_ms

/* Returns an even seq. If the slot sits at the same odd seq for VL_RECOVER_MS
 * the writer is presumed dead: force it even, mark the slot TORN, count it. */
static uint64_t wait_even(VarLed *v, VLSlot *s) {
    uint64_t q = atomic_load_explicit(&s->seq, memory_order_acquire);
    if (!(q & 1)) return q;
    uint64_t last = q, start = 0; unsigned spins = 0;
    for (;;) {
        q = atomic_load_explicit(&s->seq, memory_order_acquire);
        if (!(q & 1)) return q;
        if ((++spins & 63) == 0) {
            uint64_t now = mono_ms();
            if (!start || q != last) { start = now; last = q; }
            else if (now - start >= VL_RECOVER_MS) {
                if (atomic_compare_exchange_strong_explicit(&s->seq, &q, q + 1,
                        memory_order_acq_rel, memory_order_acquire)) {
                    atomic_fetch_or_explicit(&s->flags, VL_FLAG_TORN, memory_order_relaxed);
                    atomic_fetch_add_explicit(&v->hdr->recoveries, 1, memory_order_relaxed);
                }
                start = 0;
            }
        }
        cpu_relax();
    }
}

/* ---- seqlock/CAS write protocol (shared by every setter) ---------------- */
static uint64_t write_begin(VarLed *v, VLSlot *s) {
    for (;;) {
        uint64_t q = wait_even(v, s);
        if (atomic_compare_exchange_weak_explicit(&s->seq, &q, q + 1,
                memory_order_acq_rel, memory_order_relaxed)) {
            /* seqlock writer fence: the odd seq must be visible before any data store
             * that follows (matters on weakly ordered CPUs; free on x86) */
            atomic_thread_fence(memory_order_release);
            return q + 1;
        }
    }
}
/* Returns 0 if this writer was recovered meanwhile (its write is void). */
static int write_end(VarLed *v, VLSlot *s, uint64_t odd) {
#ifdef VL_TEST_HOOKS
    const char *e = getenv("VARLED_TEST_STALL_MS");   /* re-read: tests set it after fork */
    if (e && atol(e) > 0) vl_sleep_us((uint64_t)atol(e) * 1000);
#endif
    /* Recovered while slow? Then this write is void: touch nothing (TORN stays set). */
    if (atomic_load_explicit(&s->seq, memory_order_acquire) != odd) return 0;
    atomic_store_explicit(&s->origin, v->attach_id, memory_order_relaxed);
    atomic_fetch_and_explicit(&s->flags, (uint8_t)~VL_FLAG_TORN, memory_order_relaxed);
    atomic_fetch_add_explicit(&v->hdr->change_seq, 1, memory_order_relaxed);
    uint64_t exp = odd;
    int ok = atomic_compare_exchange_strong_explicit(&s->seq, &exp, odd + 1,
               memory_order_release, memory_order_relaxed);
    if (atomic_load_explicit(&s->flags, memory_order_relaxed) & VL_FLAG_PUBLISH)
        vl_mark_dirty(v, (uint16_t)(s - v->slots));
    return ok;
}

/* Seqlock read of the inline word. */
static int read_inline(VarLed *v, VLSlot *s, uint64_t *out) {
    for (;;) {
        uint64_t s1 = wait_even(v, s);
        uint64_t x = atomic_load_explicit(&s->inl, memory_order_relaxed);
        uint8_t fl = atomic_load_explicit(&s->flags, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&s->seq, memory_order_relaxed) != s1) continue;
        if (fl & VL_FLAG_TORN) return VL_ERR_TORN;
        *out = x;
        return VL_OK;
    }
}

static int slot_for(VarLed *v, uint16_t addr, int want_type, VLSlot **out) {
    if (!v) return VL_ERR_ARGS;
    if (addr >= atomic_load_explicit(&v->hdr->used_count, memory_order_acquire)) return VL_ERR_RANGE;
    VLSlot *s = &v->slots[addr];
    if (s->type != want_type) return VL_ERR_TYPE;
    *out = s;
    return VL_OK;
}

static int find(VarLed *v, const char *padded, uint32_t used, uint16_t *addr) {
    uint64_t first; memcpy(&first, padded, 8);
    for (uint32_t i = 0; i < used; i++) {
        const char *n = v->slots[i].name;
        uint64_t w; memcpy(&w, n, 8);
        if (w == first && memcmp(n, padded, VL_NAME_MAX) == 0) { *addr = (uint16_t)i; return 1; }
    }
    return 0;
}

const char *VarLed_ShortenKey(const char *name, char out[36]) {
    if (!name || !out) return NULL;
    size_t n = strlen(name);
    if (n <= 35) { memcpy(out, name, n); out[n] = 0; return out; }
    uint64_t h = vl_name_hash(name);
    static const char hx[] = "0123456789abcdef";
    memcpy(out, name, 18); out[18] = '~';
    for (int i = 0; i < 16; i++) out[19 + i] = hx[(h >> (60 - 4 * i)) & 15];
    out[35] = 0;
    return out;
}

/* Name table probe. Returns 1 = entry for exactly this full name, -1 = an entry with the same hash
 * but a different full name (clash), 0 = no entry (*free_idx = where it would go, or -1 if the
 * table is full). Entries are never removed or changed once live, so readers need no lock. */
static int names_probe(VarLed *v, const char *full, size_t n, uint64_t h, int64_t *free_idx) {
    uint32_t i = (uint32_t)(h & (VL_NAME_BUCKETS - 1));
    for (uint32_t step = 0; step < VL_NAME_BUCKETS; step++, i = (i + 1) & (VL_NAME_BUCKETS - 1)) {
        VLNameEnt *e = &v->names[i];
        uint32_t head = atomic_load_explicit(&e->head, memory_order_acquire);
        if (!head) { if (free_idx) *free_idx = i; return 0; }
        if (e->hash != h) continue;
        if (e->len != n) return -1;
        char buf[VL_NAME_LONG_MAX];
        if (vl_arena_read_chain(v, head, e->len, buf) != VL_OK) return -1;
        return memcmp(buf, full, n) == 0 ? 1 : -1;
    }
    if (free_idx) *free_idx = -1;
    return 0;
}

/* Validate `name` and produce the 35-char form stored in the slot. *is_long set for names > 35. */
static int prep_name(const char *name, char padded[VL_NAME_MAX], size_t *n, int *is_long) {
    if (!name) return 0;
    *n = strnlen(name, VL_NAME_LONG_MAX + 1);
    if (*n < 1 || *n > VL_NAME_LONG_MAX) return 0;
    memset(padded, 0, VL_NAME_MAX);
    *is_long = *n > 35;
    if (*is_long) VarLed_ShortenKey(name, padded); else memcpy(padded, name, *n);
    return 1;
}

int VarLed_Register(VarLed *v, const char *name, int type, uint16_t *addr) {
    char padded[VL_NAME_MAX]; size_t n; int is_long;
    if (!v || !addr || type < VL_I64 || type > VL_STRING || !prep_name(name, padded, &n, &is_long)) return VL_ERR_ARGS;
    if (vl_reg_lock(v) != 0) return VL_ERR_MAP;
    int rc = VL_OK;
    /* Decide first, allocate last: a registration that is going to fail (clash, wrong type, no free
     * slot, no name-table room) must not consume arena or name-table space, because name entries
     * are never removed. */
    uint64_t h = 0; int64_t fi = -1; int need_entry = 0;
    if (is_long) {
        h = vl_name_hash(name);
        int st = names_probe(v, name, n, h, &fi);
        if (st < 0) rc = VL_ERR_NAME_CLASH;
        else if (st == 0) need_entry = 1;
    }
    uint32_t used = atomic_load_explicit(&v->hdr->used_count, memory_order_relaxed);
    uint16_t found = 0; int have = 0;
    if (rc == VL_OK) {
        have = find(v, padded, used, &found);
        if (have && v->slots[found].type != type) rc = VL_ERR_TYPE;
        else if (!have && used >= VL_ADDR_COUNT) rc = VL_ERR_FULL;
        else if (need_entry && fi < 0) rc = VL_ERR_FULL;            /* name table has no room */
    }
    if (rc == VL_OK && need_entry) {                                /* step 1: the name entry (a stale one is harmless) */
        uint32_t head = 0;
        if ((rc = vl_arena_alloc_chain(v, name, (uint32_t)n, &head)) == VL_OK) {
            VLNameEnt *e = &v->names[fi];
            e->hash = h; e->len = (uint32_t)n;
            atomic_store_explicit(&e->head, head, memory_order_release);
        }
    }
    if (rc == VL_OK) {                                              /* step 2: the slot */
        if (have) *addr = found;
        else {
            VLSlot *s = &v->slots[used];
            memcpy(s->name, padded, VL_NAME_MAX);
            s->type = (uint8_t)type;
            atomic_store_explicit(&v->hdr->used_count, used + 1, memory_order_release);
            *addr = (uint16_t)used;
        }
    }
    vl_reg_unlock(v);
    return rc;
}

int VarLed_Lookup(VarLed *v, const char *name, uint16_t *addr) {
    char padded[VL_NAME_MAX]; size_t n; int is_long;
    if (!v || !addr || !prep_name(name, padded, &n, &is_long)) return VL_ERR_ARGS;
    if (is_long && names_probe(v, name, n, vl_name_hash(name), NULL) < 0) return VL_ERR_NOT_FOUND;   /* clash: not ours */
    uint32_t used = atomic_load_explicit(&v->hdr->used_count, memory_order_acquire);
    return find(v, padded, used, addr) ? VL_OK : VL_ERR_NOT_FOUND;
}

static int set_word(VarLed *v, uint16_t addr, int type, uint64_t bits) {
    VLSlot *s; int rc = slot_for(v, addr, type, &s);
    if (rc) return rc;
    uint64_t odd = write_begin(v, s);
    atomic_store_explicit(&s->inl, bits, memory_order_relaxed);
    write_end(v, s, odd);
    return VL_OK;
}
static int get_word(VarLed *v, uint16_t addr, int type, uint64_t *bits) {
    VLSlot *s; int rc = slot_for(v, addr, type, &s);
    if (rc) return rc;
    if (!bits) return VL_ERR_ARGS;
    return read_inline(v, s, bits);
}

int VarLed_SetI64(VarLed *v, uint16_t a, int64_t x) { return set_word(v, a, VL_I64, (uint64_t)x); }
int VarLed_GetI64(VarLed *v, uint16_t a, int64_t *x) { uint64_t b; int r = get_word(v, a, VL_I64, &b); if (!r) *x = (int64_t)b; return r; }
int VarLed_SetF64(VarLed *v, uint16_t a, double x) { uint64_t b; memcpy(&b, &x, 8); return set_word(v, a, VL_F64, b); }
int VarLed_GetF64(VarLed *v, uint16_t a, double *x) { uint64_t b; int r = get_word(v, a, VL_F64, &b); if (!r) memcpy(x, &b, 8); return r; }

/* ---- strings / bytes: chunk chain in the arena, head swapped under seq ---- */
static int slot_for_bytes(VarLed *v, uint16_t addr, VLSlot **out) {
    if (!v) return VL_ERR_ARGS;
    if (addr >= atomic_load_explicit(&v->hdr->used_count, memory_order_acquire)) return VL_ERR_RANGE;
    VLSlot *s = &v->slots[addr];
    if (s->type != VL_BYTES && s->type != VL_STRING) return VL_ERR_TYPE;
    *out = s;
    return VL_OK;
}

int VarLed_SetBytes(VarLed *v, uint16_t addr, const void *data, uint64_t len) {
    VLSlot *s; int rc = slot_for_bytes(v, addr, &s);
    if (rc) return rc;
    if (len > UINT32_MAX) return VL_ERR_RANGE;
    if (len && !data) return VL_ERR_ARGS;
    uint32_t head;
    rc = vl_arena_alloc_chain(v, data, (uint32_t)len, &head);   /* old value untouched on failure */
    if (rc) return rc;
    uint64_t odd = write_begin(v, s);
    uint32_t oldhead = atomic_load_explicit(&s->head, memory_order_relaxed);
    uint32_t oldlen = atomic_load_explicit(&s->len, memory_order_relaxed);
    atomic_store_explicit(&s->head, head, memory_order_relaxed);
    atomic_store_explicit(&s->len, (uint32_t)len, memory_order_relaxed);
    if (write_end(v, s, odd))
        vl_arena_free_chain(v, oldhead, oldlen);   /* readers mid-copy re-check seq and retry */
    return VL_OK;
}

int VarLed_GetBytes(VarLed *v, uint16_t addr, void *out, uint64_t cap, uint64_t *len) {
    VLSlot *s; int rc = slot_for_bytes(v, addr, &s);
    if (rc) return rc;
    if (!len || (cap && !out)) return VL_ERR_ARGS;
    for (;;) {
        uint64_t s1 = wait_even(v, s);
        uint8_t fl = atomic_load_explicit(&s->flags, memory_order_relaxed);
        uint32_t n = atomic_load_explicit(&s->len, memory_order_relaxed);
        uint32_t h = atomic_load_explicit(&s->head, memory_order_relaxed);
        int r;
        if (n > cap) r = VL_ERR_BUFSZ;
        else r = vl_arena_read_chain(v, h, n, out);
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&s->seq, memory_order_relaxed) != s1) continue;  /* raced a writer */
        if (fl & VL_FLAG_TORN) return VL_ERR_TORN;
        *len = n;
        return r;
    }
}
