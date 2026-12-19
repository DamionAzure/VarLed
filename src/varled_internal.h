#ifndef VARLED_INTERNAL_H
#define VARLED_INTERNAL_H
#include <stddef.h>
#include <stdint.h>
#include "varled.h"
#include "varled_os.h"

/* Shared mapping layer (varled_shm.c). `name` is a plain identifier; the
 * layer prefixes it for the OS. Mapping is sparse: nothing is pre-touched. */
void *vl_shm_create(const char *name, size_t reserve, int *err);
void *vl_shm_attach(const char *name, size_t *size_out);
void  vl_shm_unmap(void *p, size_t size);
int   vl_shm_unlink(const char *name);
/* Age in ms of the object `name` refers to (since it was created), -1 if there is none. */
long long vl_shm_age_ms(const char *name);
extern uint32_t vl_stale_ms;   /* a half-made region older than this is considered abandoned (default 2000) */
/* Region identity (POSIX st_dev/st_ino of the mapped object; 0/0 = unknown, e.g. Windows). Idle
 * expiry unlinks by name, so it must first prove the name still refers to the region it reaped. */
typedef struct { unsigned long long dev, ino; } VLShmId;
void *vl_shm_create_id(const char *name, size_t reserve, int *err, VLShmId *id);
void *vl_shm_attach_id(const char *name, size_t *size_out, VLShmId *id);
int   vl_shm_same(const char *name, const VLShmId *id);          /* 1 = name still refers to it */
int   vl_shm_unlink_if(const char *name, const VLShmId *id);     /* 0 = removed, -1 = gone/replaced */
int   vl_shm_janitor_open(const char *name, const VLShmId *id);  /* fd, -2 = a janitor already runs, -1 = failed */
int   vl_shm_fd_alive(int fd, const char *name, const VLShmId *id);   /* region still linked under a name? */

#include <stdatomic.h>
#include <stdalign.h>

#define VL_ABI_VERSION   3   /* 2: name table for long names; 3: process tokens (pid namespace aware) in attachers/reg_owner/snapshot_owner */
#define VL_ADDR_COUNT    65536
#define VL_SLOT_SIZE     64
#define VL_CHUNK_SIZE    64
#define VL_CHUNK_PAYLOAD 60
#define VL_NAME_MAX      36   /* incl. NUL: 35 usable chars */
#define VL_MAGIC         0x56415245444C4544ULL
#define VL_HEADER_BYTES  4096
#define VL_DEFAULT_ARENA ((uint64_t)1 << 30)

#define VL_MAX_ATTACH    256  /* live attachers tracked by pid; the 257th Attach gets VL_ERR_FULL */
#define VL_STATE_ACTIVE  0
#define VL_STATE_CLOSING 1
#define VL_STATE_CLOSED  2
#define VL_STATE_RECLAIM 3   /* a sole attacher is sweeping the arena for leaked chunks; binders wait */

#define VL_FLAG_PUBLISH 0x01
#define VL_FLAG_TORN    0x02

typedef struct {
    _Atomic uint64_t seq;       /* @0  */
    char     name[VL_NAME_MAX]; /* @8  */
    uint8_t  type;              /* @44 */
    _Atomic uint8_t  flags;     /* @45 */
    _Atomic uint16_t origin;    /* @46 */
    _Atomic uint32_t len;       /* @48 */
    _Atomic uint32_t head;      /* @52 */
    _Atomic uint64_t inl;       /* @56 */
} VLSlot;
_Static_assert(sizeof(VLSlot) == VL_SLOT_SIZE, "slot must be 64 bytes");
_Static_assert(offsetof(VLSlot, name) == 8 && offsetof(VLSlot, type) == 44 &&
               offsetof(VLSlot, flags) == 45 && offsetof(VLSlot, origin) == 46 &&
               offsetof(VLSlot, len) == 48 && offsetof(VLSlot, head) == 52 &&
               offsetof(VLSlot, inl) == 56, "slot layout");

typedef struct {
    /* line 0: written once at Create, read-mostly */
    _Atomic uint64_t magic;     /* written last by Create */
    uint32_t abi_version, slot_size, addr_count, chunk_size;
    uint64_t total_size, arena_off, arena_chunks;
    uint64_t key_hash;                  /* @48: 0 = no key; set before magic */
    _Atomic uint32_t idle_ttl_ms;       /* @56: 0 = never expire */
    _Atomic uint32_t state;             /* @60: VL_STATE_*; CLOSED = being/been freed, do not attach */
    /* each hot counter owns a 64-byte line: no false sharing between processes */
    _Alignas(64) _Atomic uint32_t used_count;
    _Alignas(64) _Atomic uint32_t attach_counter;
    _Alignas(64) _Atomic uint64_t change_seq;
    _Alignas(64) _Atomic uint64_t recoveries;
    _Alignas(64) _Atomic uint64_t arena_hwm;   /* next never-used chunk index (0 = null) */
    _Alignas(64) _Atomic uint64_t free_head;   /* low32 chunk index, high32 ABA tag */
    _Alignas(64) _Atomic uint64_t snapshot_owner;   /* process token, 0 = none */
    _Alignas(64) _Atomic uint64_t reg_owner;   /* registry lock: owner process token, 0 = free (stolen only if owner is provably dead) */
    _Alignas(64) _Atomic uint64_t expires_at_ms;   /* vl_now_ms() deadline; 0 = none scheduled */
    _Alignas(64) _Atomic uint32_t needs_reclaim;   /* a process died (maybe mid-write): the arena may hold leaked chunks */
    _Alignas(64) _Atomic uint64_t attachers[VL_MAX_ATTACH];   /* process token per live handle, 0 = free */
} VLHeader;
_Static_assert(sizeof(VLHeader) <= VL_HEADER_BYTES, "header fits one page");

#define VL_SLOTS_OFF   VL_HEADER_BYTES
#define VL_DIRTY_OFF   (VL_SLOTS_OFF + (size_t)VL_ADDR_COUNT * VL_SLOT_SIZE)
#define VL_DIRTY_WORDS (VL_ADDR_COUNT / 64)
#define VL_NAMES_OFF   (VL_DIRTY_OFF + (size_t)VL_DIRTY_WORDS * 8)
#define VL_NAME_BUCKETS 131072u                 /* power of two, 2x the address count: load <= 0.5 */
#define VL_NAME_LONG_MAX 4096                   /* longest accepted variable name */
#define VL_ARENA_OFF   (VL_NAMES_OFF + (size_t)VL_NAME_BUCKETS * 16)
_Static_assert(VL_SLOTS_OFF % 64 == 0 && VL_DIRTY_OFF % 64 == 0 && VL_NAMES_OFF % 64 == 0 && VL_ARENA_OFF % 64 == 0,
               "every shared section starts on a cache line (and so is naturally aligned for its atomics)");

/* Name table (open addressing, insert-only). Full text of long names lives in the chunk arena;
 * `head` != 0 marks the entry live and is stored last, with release, after hash and len. */
typedef struct { uint64_t hash; uint32_t len; _Atomic uint32_t head; } VLNameEnt;
_Static_assert(sizeof(VLNameEnt) == 16, "name entry is 16 bytes");

/* ── Atomic guarantees for memory shared between processes ─────────────────────────────────────
 * C11 lets a compiler implement an atomic with a hidden lock when the hardware has no such
 * instruction. That lock would live in each process, not in the shared region, so two processes
 * would no longer exclude each other: silent corruption. Refuse to compile unless every atomic
 * width VarLed puts in shared memory is always lock-free (2 = always), and unless each is stored
 * at a naturally aligned offset (a split atomic is not atomic on any target). */
#if defined(_MSC_VER) && !defined(__clang__)
/* MSVC: its <stdatomic.h> does not report ATOMIC_*_LOCK_FREE == 2 (a real VarLed build was refused by the
 * macro check), so check the architecture instead. With /experimental:c11atomics (set in CMakeLists.txt)
 * atomics up to 8 bytes compile to _Interlocked* operations, which are lock-free on x64 and ARM64. */
#  if !(defined(_M_X64) || defined(_M_ARM64) || defined(_M_ARM64EC))
#    error "VarLed needs always-lock-free 64-bit atomics: build for x64 or ARM64"
#  endif
#else
_Static_assert(ATOMIC_CHAR_LOCK_FREE == 2 && ATOMIC_SHORT_LOCK_FREE == 2 &&
               ATOMIC_INT_LOCK_FREE == 2 && ATOMIC_LLONG_LOCK_FREE == 2,
               "VarLed needs always-lock-free 8/16/32/64-bit atomics (shared memory cannot use a per-process lock)");
#endif
_Static_assert(sizeof(_Atomic uint8_t) == 1 && sizeof(_Atomic uint16_t) == 2 &&
               sizeof(_Atomic uint32_t) == 4 && sizeof(_Atomic uint64_t) == 8,
               "atomic types must have the same size as their plain types (no embedded lock word)");
_Static_assert(_Alignof(_Atomic uint64_t) == 8 && _Alignof(_Atomic uint32_t) == 4,
               "atomic types must be naturally aligned");

static inline uint64_t vl_name_hash(const char *s) {   /* FNV-1a-64 over the whole name (= ADS ABI 4) */
    uint64_t h = 1469598103934665603ULL;
    for (; *s; s++) { h ^= (unsigned char)*s; h *= 1099511628211ULL; }
    return h;
}

struct VarLed {
    VLHeader *hdr;
    VLSlot   *slots;
    _Atomic uint64_t *dirty;
    VLNameEnt *names;
    uint8_t  *arena;
    size_t    map_size;
    uint16_t  attach_id;
    int       att_slot;      /* index in hdr->attachers */
    uint32_t  att_pid;       /* pid that claimed it (a forked child must not release the parent's) */
    VLShmId   shm_id;        /* identity of the mapped region object (see vl_shm_unlink_if) */
    char      name[64];
    /* optional snapshot thread (varled_snapshot.c); process-local */
    vl_thread_t snap_thread;
    int       snap_running;
    uint32_t  snap_pid;      /* process that started the snapshot thread (a forked child has no such thread) */
    _Atomic int snap_stop;
    char      snap_path[512];
    int       snap_fmt;
    uint32_t  snap_interval_ms;
};

int  vl_reg_lock(VarLed *v);
int  vl_arena_reclaim(VarLed *v, uint64_t *freed);   /* caller guarantees exclusive use (see VarLed_ReclaimLeaks) */
void vl_reg_unlock(VarLed *v);

/* Chunk arena (varled_arena.c). Chains are linked by 32-bit chunk index. */
int  vl_arena_alloc_chain(VarLed *v, const void *data, uint32_t len, uint32_t *head);
int  vl_arena_read_chain(VarLed *v, uint32_t head, uint32_t len, void *out);
void vl_arena_free_chain(VarLed *v, uint32_t head, uint32_t len);

void vl_mark_dirty(VarLed *v, uint16_t addr);   /* varled_dirty.c */
#endif
