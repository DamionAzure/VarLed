#include "varled_internal.h"
#include "varled_os.h"
#include <stdlib.h>
#include <string.h>
#if !(defined(_WIN32) && !defined(__CYGWIN__))
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#endif

static uint64_t key_hash_of(const char *name, const char *key) {   /* FNV-1a over name,0,key; 0 = no key */
    if (!key) return 0;
    uint64_t h = 1469598103934665603ULL;
    for (const char *p = name; *p; p++) { h ^= (uint8_t)*p; h *= 1099511628211ULL; }
    h ^= 0; h *= 1099511628211ULL;
    for (const char *p = key; *p; p++) { h ^= (uint8_t)*p; h *= 1099511628211ULL; }
    return h ? h : 1;
}

uint32_t vl_stale_ms = 2000;

/* Region names become OS object names and are copied into a 64-byte buffer: reject what would be
 * truncated (two long names would silently alias one region) or what the OS treats as a path. */
static int valid_region_name(const char *name) {
    if (!name) return 0;
    size_t n = strnlen(name, 64);
    if (n < 1 || n > 63) return 0;
    for (size_t i = 0; i < n; i++) if (name[i] == '/' || name[i] == '\\') return 0;
    return 1;
}

static unsigned live_count(VLHeader *h) {   /* attachers whose process is alive; clears dead entries */
    unsigned n = 0;
    for (int i = 0; i < VL_MAX_ATTACH; i++) {
        uint64_t tok = atomic_load(&h->attachers[i]);
        if (!tok) continue;
        if (vl_token_alive(tok)) n++;
        else if (atomic_compare_exchange_strong(&h->attachers[i], &tok, 0))
            atomic_store(&h->needs_reclaim, 1);   /* a process died: it may have been mid-write */
    }
    return n;
}

static int claim_slot(VLHeader *h, uint64_t tok) {
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < VL_MAX_ATTACH; i++) {
            uint64_t z = 0;
            if (atomic_compare_exchange_strong(&h->attachers[i], &z, tok)) return i;
        }
        if (pass == 0) live_count(h);        /* table looked full: reclaim slots of dead processes */
    }
    return -1;
}

/* Close an idle region whose deadline has passed. Returns 1 only if THIS call closed it (caller then
 * unlinks the name). Handshake with attachers: reaper sets CLOSING then counts; an attacher claims a
 * slot then reads the state, so one of them always sees the other (all seq_cst). */
static int try_reap(VLHeader *h) {
    if (!atomic_load(&h->idle_ttl_ms)) return 0;
    uint64_t exp = atomic_load(&h->expires_at_ms);
    if (!exp || vl_now_ms() < exp) return 0;
    uint32_t st = VL_STATE_ACTIVE;
    if (!atomic_compare_exchange_strong(&h->state, &st, VL_STATE_CLOSING)) return 0;
    uint32_t cl = VL_STATE_CLOSING;
    if (live_count(h) > 0) { atomic_compare_exchange_strong(&h->state, &cl, VL_STATE_ACTIVE); return 0; }
    return atomic_compare_exchange_strong(&h->state, &cl, VL_STATE_CLOSED);
}

#if !(defined(_WIN32) && !defined(__CYGWIN__))
/* Idle-expiry janitor (at most one per region: it holds an flock on the region object, which the kernel
 * drops if it dies, so the next caller starts a replacement). A detached grandchild started when a handle
 * turns idle expiry on. It outlives
 * the caller and, unlike a timer armed by Detach, does not depend on anyone calling Detach: a last
 * attacher that exits without detaching, or is killed, is noticed by its dead pid. Loop:
 *   - leave if expiry was turned off, the region is closing/closed, or the NAME no longer refers to
 *     this region (it was destroyed, or destroyed and re-created: never touch the new one);
 *   - while nobody is live, start the idle clock if no deadline is set, and reap once it passes.
 * It is not an attacher, so it never keeps a region alive. Several janitors for one region are
 * harmless (try_reap's state CAS lets exactly one win); each exits when the region is gone. It is
 * double-forked, so on a system whose PID 1 never reaps orphans (a container without an init) its
 * exited zombie lingers until the container stops. */
static void spawn_janitor(VarLed *v) {
    int lfd = vl_shm_janitor_open(v->name, &v->shm_id);   /* -2: one is already watching this region */
    if (lfd < 0) return;
    pid_t p = fork();
    if (p < 0) { close(lfd); return; }
    if (p > 0) { close(lfd); waitpid(p, NULL, 0); return; }   /* the janitor's copy of lfd keeps the lock */
    if (fork() != 0) _exit(0);
    setsid();
    int fd = open("/dev/null", O_RDWR);
    if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
    long mx = sysconf(_SC_OPEN_MAX); if (mx < 0 || mx > 4096) mx = 4096;
    for (int i = 3; i < mx; i++) if (i != lfd) close(i);   /* never hold the parent's pipes/sockets open (would block their EOF) */
    VLHeader *h = v->hdr; char name[sizeof v->name]; memcpy(name, v->name, sizeof name); VLShmId id = v->shm_id;
    for (;;) {
        if (!atomic_load(&h->idle_ttl_ms) || atomic_load(&h->state) != VL_STATE_ACTIVE) _exit(0);
        if (!vl_shm_fd_alive(lfd, name, &id)) _exit(0);     /* region was destroyed: fstat only, no name lookups */
        unsigned wait_us = 100000;           /* region in use: a slow poll is enough (~10 wakeups/s) */
        if (live_count(h) == 0) {
            uint64_t now = vl_now_ms(), exp = atomic_load(&h->expires_at_ms);
            wait_us = 20000;                 /* idle, grace period running: poll finely so it frees on time */
            if (!exp) {
                uint64_t e = now + atomic_load(&h->idle_ttl_ms);
                uint64_t z = 0; atomic_compare_exchange_strong(&h->expires_at_ms, &z, e ? e : 1);
            } else if (now >= exp && try_reap(h)) { vl_shm_unlink_if(name, &id); _exit(0); }
        }
        vl_sleep_us(wait_us);
    }
}
#else
static void spawn_janitor(VarLed *v) { (void)v; }
#endif

static int vl_reg_trylock(VarLed *v);

/* Registry lock held by the caller. Handshake with binders (same idea as try_reap): set RECLAIM, then
 * count. A binder claims its slot then reads the state, so either it sees RECLAIM and waits, or we
 * see its slot and back off with VL_ERR_BUSY; nobody can start writing during the sweep. */
static int reclaim_exclusive(VarLed *v, uint64_t *freed) {
    VLHeader *h = v->hdr;
    uint32_t st = VL_STATE_ACTIVE;
    if (!atomic_compare_exchange_strong(&h->state, &st, VL_STATE_RECLAIM)) return VL_ERR_BUSY;
    int rc;
    if (live_count(h) != 1) rc = VL_ERR_BUSY;
    else { atomic_store(&h->needs_reclaim, 0); rc = vl_arena_reclaim(v, freed); }
    uint32_t cur = VL_STATE_RECLAIM;
    atomic_compare_exchange_strong(&h->state, &cur, VL_STATE_ACTIVE);
    if (rc == VL_ERR_BUSY && freed) *freed = 0;
    return rc;
}

static int bind_handle(void *base, size_t size, const char *name, const VLShmId *id, VarLed **out) {
    VLHeader *h = base;
    if (((uintptr_t)base & 63) != 0) {           /* every atomic in the region assumes a 64-byte-aligned base: check before touching any */
        vl_shm_unmap(base, size); return VL_ERR_MAP;
    }
    uint32_t pid = vl_pid();
    int slot = claim_slot(h, vl_my_token());
    if (slot < 0) { vl_shm_unmap(base, size); return VL_ERR_FULL; }
    uint64_t waited = 0, t0 = 0;
    for (;;) {                                   /* claimed first, now check the region is not being closed */
        uint32_t st = atomic_load(&h->state);
        if (st == VL_STATE_CLOSED) { atomic_store(&h->attachers[slot], 0); vl_shm_unmap(base, size); return VL_ERR_NOT_FOUND; }
        if (st == VL_STATE_ACTIVE) break;
        if (st == VL_STATE_RECLAIM) {            /* a sole attacher is sweeping the arena: wait, unless it died doing so */
            uint64_t o = atomic_load(&h->reg_owner);
            if (!o || !vl_token_alive(o)) {
                uint32_t rc_ = VL_STATE_RECLAIM;
                if (atomic_compare_exchange_strong(&h->state, &rc_, VL_STATE_ACTIVE)) atomic_store(&h->needs_reclaim, 1);
            }
            vl_yield(); continue;
        }
        if (!t0) t0 = vl_now_ms();
        waited = vl_now_ms() - t0;
        if (waited >= 50) { uint32_t cl = VL_STATE_CLOSING; atomic_compare_exchange_strong(&h->state, &cl, VL_STATE_ACTIVE); }
        vl_yield();
    }
    atomic_store(&h->expires_at_ms, 0);          /* attaching cancels a pending idle expiry */
    VarLed *v = calloc(1, sizeof *v);
    if (!v) { atomic_store(&h->attachers[slot], 0); vl_shm_unmap(base, size); return VL_ERR_MAP; }
    v->hdr = base;
    v->slots = (VLSlot *)((uint8_t *)base + VL_SLOTS_OFF);
    v->dirty = (_Atomic uint64_t *)((uint8_t *)base + VL_DIRTY_OFF);
    v->names = (VLNameEnt *)((uint8_t *)base + VL_NAMES_OFF);
    v->arena = (uint8_t *)base + v->hdr->arena_off;
    v->map_size = size;
    v->att_slot = slot; v->att_pid = pid; v->shm_id = *id;
    strncpy(v->name, name, sizeof v->name - 1);
    v->attach_id = (uint16_t)(atomic_fetch_add(&v->hdr->attach_counter, 1) + 1);
    /* A process that died may have been mid-write and left arena chunks nobody owns. If we are the only
     * live attacher, take them back now. Never waits: if the registry lock is busy the dead entries
     * stay flagged and the next Attach tries again. */
    if (vl_reg_trylock(v) == 0) {
        live_count(h);                        /* notices dead attachers and raises needs_reclaim */
        if (atomic_load(&h->needs_reclaim)) reclaim_exclusive(v, NULL);
        vl_reg_unlock(v);
    }
    *out = v;
    return VL_OK;
}

int VarLed_CreateKeyed(const char *name, uint64_t arena_max_bytes, const char *key, VarLed **out) {
    if (!valid_region_name(name) || !out || (key && !*key)) return VL_ERR_ARGS;
    if (arena_max_bytes == 0) arena_max_bytes = VL_DEFAULT_ARENA;
    arena_max_bytes &= ~(uint64_t)(VL_CHUNK_SIZE - 1);
    if (arena_max_bytes < 2 * VL_CHUNK_SIZE) return VL_ERR_ARGS;
    size_t total = VL_ARENA_OFF + (size_t)arena_max_bytes;
    int err = VL_ERR_MAP;
    VLShmId id = {0, 0};
    void *base = vl_shm_create_id(name, total, &err, &id);
    if (!base) return err;
    VLHeader *h = base;                       /* fresh shm is zero-filled */
    h->abi_version = VL_ABI_VERSION;
    h->slot_size = VL_SLOT_SIZE;
    h->addr_count = VL_ADDR_COUNT;
    h->chunk_size = VL_CHUNK_SIZE;
    h->total_size = total;
    h->arena_off = VL_ARENA_OFF;
    h->arena_chunks = arena_max_bytes / VL_CHUNK_SIZE;
    h->key_hash = key_hash_of(name, key);
    atomic_store(&h->arena_hwm, 1);           /* index 0 is the null link */
    atomic_store_explicit(&h->magic, VL_MAGIC, memory_order_release);
    return bind_handle(base, total, name, &id, out);
}

int VarLed_Create(const char *name, uint64_t arena_max_bytes, VarLed **out) {
    return VarLed_CreateKeyed(name, arena_max_bytes, NULL, out);
}

int VarLed_CreateOrAttachKeyed(const char *name, uint64_t arena_max_bytes, const char *key, VarLed **out) {
    int rc = VL_ERR_MAP;
    for (int i = 0; i < 20; i++) {   /* retry covers a region created, destroyed or expiring between our two calls */
        rc = VarLed_CreateKeyed(name, arena_max_bytes, key, out);
        if (rc != VL_ERR_EXISTS) return rc;
        rc = VarLed_AttachKeyed(name, key, out);
        if (rc != VL_ERR_NOT_FOUND && rc != VL_ERR_MAP) return rc;
        vl_sleep_us(1000);
    }
    if (rc == VL_ERR_NOT_FOUND || rc == VL_ERR_MAP) {
        /* An object exists but never becomes attachable: its creator died during setup. Only an object
         * older than vl_stale_ms is treated so (real setup takes microseconds); then remove and retry. */
        long long age = vl_shm_age_ms(name);
        if (age >= 0 && age > (long long)vl_stale_ms) {
            vl_shm_unlink(name);
            rc = VarLed_CreateKeyed(name, arena_max_bytes, key, out);
            if (rc == VL_ERR_EXISTS) rc = VarLed_AttachKeyed(name, key, out);   /* another process recovered it first */
        }
    }
    return rc;
}
int VarLed_CreateOrAttach(const char *name, uint64_t arena_max_bytes, VarLed **out) {
    return VarLed_CreateOrAttachKeyed(name, arena_max_bytes, NULL, out);
}

int VarLed_AttachKeyed(const char *name, const char *key, VarLed **out) {
    if (!valid_region_name(name) || !out || (key && !*key)) return VL_ERR_ARGS;
    size_t size = 0; VLShmId id = {0, 0};
    void *base = vl_shm_attach_id(name, &size, &id);
    if (!base) return VL_ERR_NOT_FOUND;
    VLHeader *h = base;
    int bad = 0, notready = 0;
    if (size < VL_ARENA_OFF) notready = 1;
    else if (atomic_load_explicit(&h->magic, memory_order_acquire) == 0) notready = 1;
    else if (h->magic != VL_MAGIC || h->abi_version != VL_ABI_VERSION ||
             h->slot_size != VL_SLOT_SIZE || h->addr_count != VL_ADDR_COUNT ||
             h->chunk_size != VL_CHUNK_SIZE || h->total_size != size) bad = 1;
    if (notready || bad) { vl_shm_unmap(base, size); return bad ? VL_ERR_ABI : VL_ERR_NOT_FOUND; }
    if (h->key_hash != key_hash_of(name, key)) { vl_shm_unmap(base, size); return VL_ERR_KEY; }
    if (try_reap(h)) { vl_shm_unmap(base, size); vl_shm_unlink_if(name, &id); return VL_ERR_NOT_FOUND; }   /* expired while idle (only if the name still refers to THIS region) */
    return bind_handle(base, size, name, &id, out);
}
int VarLed_Attach(const char *name, VarLed **out) { return VarLed_AttachKeyed(name, NULL, out); }

int VarLed_SetIdleTimeout(VarLed *v, uint32_t ms) {
    if (!v) return VL_ERR_ARGS;
    atomic_store(&v->hdr->idle_ttl_ms, ms);
    if (!ms) atomic_store(&v->hdr->expires_at_ms, 0);
    else spawn_janitor(v);       /* expiry must not depend on every attacher calling Detach */
    return VL_OK;
}

int VarLed_SweepExpired(const char *name) {
    if (!valid_region_name(name)) return VL_ERR_ARGS;
    size_t size = 0; VLShmId id = {0, 0};
    void *base = vl_shm_attach_id(name, &size, &id);
    if (!base) {                                    /* missing, or an object that was never sized (creator died) */
        long long age = vl_shm_age_ms(name);
        if (age < 0) return VL_ERR_NOT_FOUND;
        if (age > (long long)vl_stale_ms) { vl_shm_unlink(name); return 1; }
        return 0;
    }
    VLHeader *h = base;
    if (size < VL_ARENA_OFF || atomic_load_explicit(&h->magic, memory_order_acquire) != VL_MAGIC) {
        int abandoned = size < VL_ARENA_OFF || atomic_load_explicit(&h->magic, memory_order_acquire) == 0;
        vl_shm_unmap(base, size);
        if (abandoned && vl_shm_age_ms(name) > (long long)vl_stale_ms) { vl_shm_unlink(name); return 1; }   /* creator died mid-setup */
        return abandoned ? 0 : VL_ERR_NOT_FOUND;
    }
    int freed = 0;
    uint32_t ttl = atomic_load(&h->idle_ttl_ms);
    if (ttl && atomic_load(&h->state) == VL_STATE_ACTIVE && live_count(h) == 0) {
        if (!atomic_load(&h->expires_at_ms)) { uint64_t e = vl_now_ms() + ttl; atomic_store(&h->expires_at_ms, e ? e : 1); }
        else freed = try_reap(h);
    }
    vl_shm_unmap(base, size);
    if (freed && vl_shm_unlink_if(name, &id) != 0) freed = 0;   /* name was re-used by a new region: leave it */
    return freed;
}

void VarLed_Detach(VarLed *v) {
    if (!v) return;
    VarLed_SnapshotStop(v);
    VLHeader *h = v->hdr;
    if (v->att_pid == vl_pid()) atomic_store(&h->attachers[v->att_slot], 0);
    uint32_t ttl = atomic_load(&h->idle_ttl_ms);
    if (ttl && atomic_load(&h->state) == VL_STATE_ACTIVE && live_count(h) == 0) {
        uint64_t e = vl_now_ms() + ttl;
        atomic_store(&h->expires_at_ms, e ? e : 1);
        spawn_janitor(v);    /* no-op if this handle already started one (e.g. ttl was set by another process) */
    }
    vl_shm_unmap(v->hdr, v->map_size);
    free(v);
}

int VarLed_ReclaimLeaks(VarLed *v, uint64_t *freed) {
    if (!v) return VL_ERR_ARGS;
    if (vl_reg_lock(v) != 0) return VL_ERR_MAP;
    int rc = reclaim_exclusive(v, freed);
    vl_reg_unlock(v);
    return rc;
}

int VarLed_Destroy(const char *name) {
    if (!valid_region_name(name)) return VL_ERR_ARGS;
    return vl_shm_unlink(name) == 0 ? VL_OK : VL_ERR_NOT_FOUND;
}

uint16_t VarLed_AttachId(const VarLed *v) { return v->attach_id; }
uint32_t VarLed_AbiVersion(void) { return VL_ABI_VERSION; }
uint32_t VarLed_SlotSize(void) { return VL_SLOT_SIZE; }

int64_t VarLed_FieldOffset(const char *f) {
    if (!f) return -1;
    if (!strcmp(f, "seq"))    return offsetof(VLSlot, seq);
    if (!strcmp(f, "name"))   return offsetof(VLSlot, name);
    if (!strcmp(f, "type"))   return offsetof(VLSlot, type);
    if (!strcmp(f, "flags"))  return offsetof(VLSlot, flags);
    if (!strcmp(f, "origin")) return offsetof(VLSlot, origin);
    if (!strcmp(f, "len"))    return offsetof(VLSlot, len);
    if (!strcmp(f, "head"))   return offsetof(VLSlot, head);
    if (!strcmp(f, "inline")) return offsetof(VLSlot, inl);
    return -1;
}

/* Registry lock: a pid in the header. Waiters steal it only if the owner process is dead
 * (checked after 50 ms), so a crashed registrar cannot wedge the region and a live, merely
 * slow owner is never stolen from. A half-finished Register is harmless: the slot only
 * becomes visible when used_count advances, which is its last step. */
int vl_reg_lock(VarLed *v) {
    uint64_t me = vl_my_token(), last = 0, start = 0; unsigned spins = 0;
    for (;;) {
        uint64_t cur = 0;
        if (atomic_compare_exchange_strong_explicit(&v->hdr->reg_owner, &cur, me,
                memory_order_acquire, memory_order_relaxed)) return 0;
        if ((++spins & 63) == 0) {
            uint64_t now = vl_now_ms();
            if (cur != last || !start) { last = cur; start = now; }
            else if (now - start >= 50 && !vl_token_alive(cur) &&
                     atomic_compare_exchange_strong_explicit(&v->hdr->reg_owner, &cur, me,
                         memory_order_acquire, memory_order_relaxed)) return 0;
        }
        vl_yield();
    }
}
/* One attempt, never waits (Attach must not block behind a slow registry-lock holder). 0 = acquired. */
static int vl_reg_trylock(VarLed *v) {
    uint64_t cur = 0;
    return atomic_compare_exchange_strong_explicit(&v->hdr->reg_owner, &cur, vl_my_token(),
               memory_order_acquire, memory_order_relaxed) ? 0 : -1;
}
void vl_reg_unlock(VarLed *v) { atomic_store_explicit(&v->hdr->reg_owner, 0, memory_order_release); }
