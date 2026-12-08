#ifndef VARLED_H
#define VARLED_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

#define VL_OK            0
#define VL_ERR_MAP      -1
#define VL_ERR_NOT_FOUND -2
#define VL_ERR_EXISTS   -3
#define VL_ERR_ABI      -4
#define VL_ERR_FULL     -5
#define VL_ERR_TYPE     -6
#define VL_ERR_ARENA_FULL -7
#define VL_ERR_ARGS     -8
#define VL_ERR_RANGE    -9
#define VL_ERR_TORN    -10
#define VL_ERR_BUFSZ   -11
#define VL_ERR_KEY     -12   /* wrong or missing access key */
#define VL_ERR_NAME_CLASH -13 /* a different long name already owns this name's short-key hash */
#define VL_ERR_BUSY    -14   /* other live attachers: the operation needs the region to itself */

#define VL_I64    1
#define VL_F64    2
#define VL_BYTES  3
#define VL_STRING 4

typedef struct VarLed VarLed;

int  VarLed_Create(const char *name, uint64_t arena_max_bytes, VarLed **out);
int  VarLed_Attach(const char *name, VarLed **out);
/* Create the region if missing, otherwise attach to the existing one (leftover data is kept;
 * arena_max_bytes is ignored when attaching). Safe when several processes race to start. */
int  VarLed_CreateOrAttach(const char *name, uint64_t arena_max_bytes, VarLed **out);
void VarLed_Detach(VarLed *v);   /* "this program is done": also starts the idle timer if it was the last one */

/* Variable names: up to 4096 chars. Names of 35 chars or fewer are used as they are. Longer names
 * take ONE slot under the ADS ABI 4 short form (first 18 chars + '~' + 16 hex digits of FNV-1a-64
 * over the whole name), so an ADS message key for the same long name is byte-identical. Writes the
 * form VarLed stores into `out` (>= 36 bytes) and returns it; NULL on bad arguments. */
const char *VarLed_ShortenKey(const char *name, char out[36]);

/* Access keys (optional). A key is a courtesy lock checked at attach time, stored only as a hash:
 * programs that attach without the right key get VL_ERR_KEY. It is NOT a security boundary against
 * a hostile process that can open the mapping itself; the OS permissions on the region (owner-only)
 * are the real gate. key == NULL means "no key". An empty key is VL_ERR_ARGS. */
int  VarLed_CreateKeyed(const char *name, uint64_t arena_max_bytes, const char *key, VarLed **out);
int  VarLed_AttachKeyed(const char *name, const char *key, VarLed **out);
int  VarLed_CreateOrAttachKeyed(const char *name, uint64_t arena_max_bytes, const char *key, VarLed **out);

/* Idle expiry (optional, off by default). Region-wide: once no live attacher is left (all detached,
 * exited without detaching, or killed) and `ms` milliseconds pass with nobody attaching, the region is
 * freed. Attaching inside the grace period cancels it. POSIX: SetIdleTimeout starts a small detached
 * janitor process that watches liveness by pid (so it does NOT depend on anyone calling Detach) and
 * frees the region on time; it removes the name only if the name still refers to the region it reaped,
 * so destroying and re-creating a region under the same name is safe. Windows: the region is freed by
 * the next Attach/VarLed_SweepExpired that notices the deadline. At most one janitor runs per region. Liveness is by pid, so processes in
 * different PID namespaces that share the region storage must not use idle expiry.
 * ms == 0 turns expiry off. */
int  VarLed_SetIdleTimeout(VarLed *v, uint32_t ms);
/* Free `name` now if its idle deadline has passed. Returns 1 if freed, 0 if not (a region that is
 * idle but has no deadline yet gets its grace clock started), VL_ERR_NOT_FOUND if no such region. */
int  VarLed_SweepExpired(const char *name);
/* Frees arena chunks that no variable or long name owns. A writer killed mid-write leaves its
 * half-built value behind, and the arena has no owner to give it back to. This finds every chunk
 * reachable from a variable or name and returns the rest to the free list. It runs automatically when
 * a process attaches as the ONLY live attacher after another process has died, so crashed writers do
 * not accumulate; call it yourself only to reclaim sooner. Returns VL_ERR_BUSY (and does nothing) if
 * any other handle is attached (a live writer's unpublished value would look like a leak), and any
 * Attach that races with it waits for it to finish. Handles in the same process count as attached.
 * *freed (optional) receives the number of chunks returned. */
int  VarLed_ReclaimLeaks(VarLed *v, uint64_t *freed);
int  VarLed_Destroy(const char *name);
uint16_t VarLed_AttachId(const VarLed *v);

int VarLed_Register(VarLed *v, const char *name, int type, uint16_t *addr);
int VarLed_Lookup(VarLed *v, const char *name, uint16_t *addr);
int VarLed_SetI64(VarLed *v, uint16_t addr, int64_t x);
int VarLed_GetI64(VarLed *v, uint16_t addr, int64_t *x);
int VarLed_SetF64(VarLed *v, uint16_t addr, double x);
int VarLed_GetF64(VarLed *v, uint16_t addr, double *x);

int VarLed_SetBytes(VarLed *v, uint16_t addr, const void *data, uint64_t len);
int VarLed_GetBytes(VarLed *v, uint16_t addr, void *out, uint64_t cap, uint64_t *len);

typedef struct { char name[36]; uint8_t type; uint8_t flags; uint16_t origin; } VLInfo;

int    VarLed_SetPublish(VarLed *v, uint16_t addr, int on);
size_t VarLed_DrainDirty(VarLed *v, uint16_t *addrs, size_t max);
int    VarLed_GetInfo(VarLed *v, uint16_t addr, VLInfo *out);

#define VL_FMT_TXT 0
#define VL_FMT_MD  1
int  VarLed_SnapshotNow(VarLed *v, const char *path, int fmt);
int  VarLed_SnapshotStart(VarLed *v, const char *path, int fmt, uint32_t interval_ms);
void VarLed_SnapshotStop(VarLed *v);

uint32_t VarLed_AbiVersion(void);
uint32_t VarLed_SlotSize(void);
int64_t  VarLed_FieldOffset(const char *field);

#ifdef __cplusplus
}
#endif
#endif
