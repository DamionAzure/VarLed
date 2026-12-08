/* Known-limit fixes: (1) liveness is namespace-aware (a holder we cannot see is presumed alive),
 * (2) a region whose creator died during setup is recovered. POSIX only (fork). */
#include "vl_test.h"
#include "varled.h"
#include "varled_internal.h"
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>

extern uint32_t vl_stale_ms;

static pid_t dead_pid(void) { pid_t d = fork(); if (d == 0) _exit(0); int st; waitpid(d, &st, 0); return d; }
static uint64_t foreign_token(pid_t pid) { return ((uint64_t)(vl_pidns() ^ 0x5a5a5a5au) << 32) | (uint32_t)pid; }
static int region_exists(const char *n) { return vl_shm_age_ms(n) >= 0; }

static void test_tokens(void) {
    pid_t d = dead_pid();
    CHECK(vl_token_alive(vl_my_token()));
    CHECK(!vl_token_alive(vl_token_of_pid((uint32_t)d)));       /* same namespace, process gone: dead */
    CHECK(vl_token_alive(foreign_token(d)));                    /* other namespace: cannot tell, presumed alive */
    CHECK((uint32_t)vl_my_token() == vl_pid());
}

static void test_foreign_holder_keeps_region_alive(void) {
    VarLed_Destroy("vlm1");
    VarLed *a = NULL; pid_t d = dead_pid();
    CHECK(VarLed_Create("vlm1", 1 << 20, &a) == VL_OK);
    atomic_store(&a->hdr->idle_ttl_ms, 100);                    /* header only: no janitor in this test */
    atomic_store(&a->hdr->attachers[a->att_slot], 0);           /* our own slot gone ... */
    atomic_store(&a->hdr->attachers[5], foreign_token(d));      /* ... a holder in another namespace remains */
    CHECK(VarLed_SweepExpired("vlm1") == 0);
    usleep(300000);
    CHECK(VarLed_SweepExpired("vlm1") == 0);                    /* never freed from under it */
    CHECK(region_exists("vlm1"));
    atomic_store(&a->hdr->attachers[5], vl_token_of_pid((uint32_t)d));   /* same-namespace dead holder: reclaimable */
    CHECK(VarLed_SweepExpired("vlm1") == 0);                    /* clock starts */
    usleep(300000);
    CHECK(VarLed_SweepExpired("vlm1") == 1);
    VarLed_Detach(a);
}

static void test_foreign_registry_owner_not_stolen(void) {
    VarLed_Destroy("vlm2");
    VarLed *v = NULL; CHECK(VarLed_Create("vlm2", 1 << 20, &v) == VL_OK);
    atomic_store(&v->hdr->reg_owner, foreign_token(dead_pid()));
    pid_t c = fork();
    if (c == 0) { uint16_t a; alarm(1); VarLed_Register(v, "x", VL_I64, &a); _exit(0); }
    int st; waitpid(c, &st, 0);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGALRM);          /* still waiting after 1 s: not stolen */
    atomic_store(&v->hdr->reg_owner, 0);
    VarLed_Detach(v); VarLed_Destroy("vlm2");
}

static void test_foreign_snapshot_owner_not_replaced(void) {
    VarLed_Destroy("vlm3");
    VarLed *v = NULL; CHECK(VarLed_Create("vlm3", 1 << 20, &v) == VL_OK);
    atomic_store(&v->hdr->snapshot_owner, foreign_token(dead_pid()));
    CHECK(VarLed_SnapshotStart(v, "/tmp/vlm3.txt", VL_FMT_TXT, 100) == VL_ERR_EXISTS);
    atomic_store(&v->hdr->snapshot_owner, 0);
    VarLed_Detach(v); VarLed_Destroy("vlm3");
}

static void leave_half_made(const char *name, int size_zero) {      /* what a creator that died mid-setup leaves */
    if (size_zero) { char full[80]; snprintf(full, sizeof full, "/varled-%s", name); int fd = shm_open(full, O_CREAT | O_EXCL | O_RDWR, 0600); if (fd >= 0) close(fd); return; }
    int err; void *p = vl_shm_create(name, VL_ARENA_OFF + 4096, &err);   /* full size, header never finished */
    if (p) vl_shm_unmap(p, VL_ARENA_OFF + 4096);
}

static void test_stale_incomplete_region_is_recovered(void) {
    vl_stale_ms = 150;
    for (int size_zero = 0; size_zero < 2; size_zero++) {
        const char *n = size_zero ? "vlm5" : "vlm4";
        VarLed_Destroy(n);
        leave_half_made(n, size_zero);
        VarLed *v = NULL;
        CHECK(VarLed_CreateOrAttach(n, 1 << 20, &v) != VL_OK);   /* young: might still be a live creator, leave it */
        CHECK(region_exists(n));
        usleep(300000);
        CHECK(VarLed_CreateOrAttach(n, 1 << 20, &v) == VL_OK);   /* old enough: removed and re-created */
        uint16_t a; CHECK(VarLed_Register(v, "k", VL_I64, &a) == VL_OK);
        VarLed_Detach(v); VarLed_Destroy(n);
    }
    VarLed_Destroy("vlm6"); leave_half_made("vlm6", 0); usleep(300000);
    CHECK(VarLed_SweepExpired("vlm6") == 1);                      /* the sweeper clears such leftovers too */
    CHECK(!region_exists("vlm6"));
    vl_stale_ms = 60000;
    VarLed_Destroy("vlm7"); leave_half_made("vlm7", 0); usleep(200000);
    VarLed *v = NULL;
    CHECK(VarLed_CreateOrAttach("vlm7", 1 << 20, &v) != VL_OK && region_exists("vlm7"));   /* never touched while young */
    VarLed_Destroy("vlm7");
    vl_stale_ms = 2000;
}

int main(void) {
    test_tokens(); test_foreign_holder_keeps_region_alive(); test_foreign_registry_owner_not_stolen();
    test_foreign_snapshot_owner_not_replaced(); test_stale_incomplete_region_is_recovered();
    VL_DONE();
}
