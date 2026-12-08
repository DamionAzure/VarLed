/* Access keys, live-attacher table, idle expiry + reaper. POSIX only (fork). */
#include "vl_test.h"
#include "varled.h"
#include "varled_internal.h"
#include <unistd.h>
#include <sys/wait.h>

static int region_exists(const char *n) {
    size_t sz = 0; void *p = vl_shm_attach(n, &sz);
    if (p) vl_shm_unmap(p, sz);
    return p != NULL;
}

static void test_keys(void) {
    VarLed_Destroy("vlk1");
    VarLed *a = NULL, *b = NULL; uint16_t ad, bd; int64_t x = 0;
    CHECK(VarLed_CreateKeyed("vlk1", 1 << 20, "s3cret", &a) == VL_OK);
    CHECK(VarLed_Register(a, "k", VL_I64, &ad) == VL_OK && VarLed_SetI64(a, ad, 11) == VL_OK);
    CHECK(VarLed_AttachKeyed("vlk1", "s3cret", &b) == VL_OK);
    CHECK(VarLed_Lookup(b, "k", &bd) == VL_OK && VarLed_GetI64(b, bd, &x) == VL_OK && x == 11);
    VarLed_Detach(b); b = NULL;
    CHECK(VarLed_AttachKeyed("vlk1", "wrong", &b) == VL_ERR_KEY && b == NULL);
    CHECK(VarLed_Attach("vlk1", &b) == VL_ERR_KEY && b == NULL);
    CHECK(VarLed_CreateOrAttachKeyed("vlk1", 0, "wrong", &b) == VL_ERR_KEY);
    CHECK(VarLed_CreateOrAttachKeyed("vlk1", 0, "s3cret", &b) == VL_OK);
    VarLed_Detach(b); VarLed_Detach(a);
    CHECK(VarLed_Destroy("vlk1") == VL_OK);
    CHECK(VarLed_CreateKeyed("vlk1", 1 << 20, "", &a) == VL_ERR_ARGS);
    /* unkeyed region rejects a key; keyed attach to it fails, plain attach works */
    CHECK(VarLed_Create("vlk2", 1 << 20, &a) == VL_OK);
    CHECK(VarLed_AttachKeyed("vlk2", "s3cret", &b) == VL_ERR_KEY);
    CHECK(VarLed_Attach("vlk2", &b) == VL_OK);
    VarLed_Detach(b); VarLed_Detach(a); VarLed_Destroy("vlk2");
}

static void test_attacher_table(void) {
    VarLed_Destroy("vlt1");
    VarLed *h[VL_MAX_ATTACH + 1], *extra = NULL;
    CHECK(VarLed_Create("vlt1", 1 << 20, &h[0]) == VL_OK);
    for (int i = 1; i < VL_MAX_ATTACH; i++) CHECK(VarLed_Attach("vlt1", &h[i]) == VL_OK);
    CHECK(VarLed_Attach("vlt1", &extra) == VL_ERR_FULL);
    VarLed_Detach(h[7]);
    CHECK(VarLed_Attach("vlt1", &extra) == VL_OK);          /* freed slot is reusable */
    VarLed_Detach(extra);
    for (int i = 0; i < VL_MAX_ATTACH; i++) if (i != 7) VarLed_Detach(h[i]);
    VarLed_Destroy("vlt1");
    /* slots left behind by dead processes are reclaimed */
    CHECK(VarLed_Create("vlt2", 1 << 20, &h[0]) == VL_OK);
    pid_t c = fork(); if (c == 0) _exit(0);
    int st; waitpid(c, &st, 0);
    for (int i = 0; i < VL_MAX_ATTACH; i++) {
        uint64_t z = 0; atomic_compare_exchange_strong(&h[0]->hdr->attachers[i], &z, vl_token_of_pid((uint32_t)c));
    }
    CHECK(VarLed_Attach("vlt2", &extra) == VL_OK);
    VarLed_Detach(extra); VarLed_Detach(h[0]); VarLed_Destroy("vlt2");
}

static void test_no_timeout_persists(void) {
    VarLed_Destroy("vle0");
    VarLed *a = NULL;
    CHECK(VarLed_Create("vle0", 1 << 20, &a) == VL_OK);
    VarLed_Detach(a);
    usleep(300000);
    CHECK(region_exists("vle0"));                            /* default: lives until Destroy */
    VarLed_Destroy("vle0");
}

static void test_idle_expiry_frees_region(void) {
    VarLed_Destroy("vle1");
    VarLed *a = NULL, *b = NULL;
    CHECK(VarLed_Create("vle1", 1 << 20, &a) == VL_OK);
    CHECK(VarLed_SetIdleTimeout(a, 150) == VL_OK);
    VarLed_Detach(a);
    CHECK(region_exists("vle1"));                            /* grace period */
    usleep(700000);
    CHECK(!region_exists("vle1"));                           /* freed with nobody touching it */
    CHECK(VarLed_Attach("vle1", &b) == VL_ERR_NOT_FOUND);
}

static void test_attach_cancels_expiry(void) {
    VarLed_Destroy("vle2");
    VarLed *a = NULL, *b = NULL; uint16_t ad; int64_t x = 0;
    CHECK(VarLed_Create("vle2", 1 << 20, &a) == VL_OK);
    CHECK(VarLed_Register(a, "k", VL_I64, &ad) == VL_OK && VarLed_SetI64(a, ad, 5) == VL_OK);
    CHECK(VarLed_SetIdleTimeout(a, 300) == VL_OK);
    VarLed_Detach(a);
    usleep(100000);
    CHECK(VarLed_Attach("vle2", &b) == VL_OK);               /* within grace: data kept */
    usleep(800000);                                          /* well past the old deadline */
    CHECK(region_exists("vle2"));
    CHECK(VarLed_Lookup(b, "k", &ad) == VL_OK && VarLed_GetI64(b, ad, &x) == VL_OK && x == 5);
    VarLed_Detach(b);
    usleep(900000);
    CHECK(!region_exists("vle2"));                           /* and it expires again afterwards */
}

static void test_dead_attacher_does_not_hold_region(void) {
    VarLed_Destroy("vle3");
    VarLed *a = NULL;
    CHECK(VarLed_Create("vle3", 1 << 20, &a) == VL_OK);
    CHECK(VarLed_SetIdleTimeout(a, 150) == VL_OK);
    pid_t c = fork();
    if (c == 0) { VarLed *q = NULL; if (VarLed_Attach("vle3", &q)) _exit(2); _exit(0); }   /* dies attached */
    int st; waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    VarLed_Detach(a);
    usleep(700000);
    CHECK(!region_exists("vle3"));
}

static void test_forked_child_detach_keeps_parent_alive(void) {
    VarLed_Destroy("vle4");
    VarLed *a = NULL;
    CHECK(VarLed_Create("vle4", 1 << 20, &a) == VL_OK);
    CHECK(VarLed_SetIdleTimeout(a, 100) == VL_OK);
    pid_t c = fork();
    if (c == 0) { VarLed_Detach(a); _exit(0); }              /* child detaches the inherited handle */
    int st; waitpid(c, &st, 0);
    usleep(500000);
    CHECK(region_exists("vle4"));                            /* parent is still attached */
    VarLed_Detach(a);
    usleep(700000);
    CHECK(!region_exists("vle4"));
}

static void test_sweep_expired(void) {
    VarLed_Destroy("vle5");
    VarLed *a = NULL;
    CHECK(VarLed_SweepExpired("vle5") == VL_ERR_NOT_FOUND);
    CHECK(VarLed_Create("vle5", 1 << 20, &a) == VL_OK);
    /* Set the timeout in the header directly: VarLed_SetIdleTimeout would also start the janitor,
     * which (correctly) frees this region by itself and would race the manual sweeps under test. */
    atomic_store(&a->hdr->idle_ttl_ms, 100);
    CHECK(VarLed_SweepExpired("vle5") == 0);                 /* attached: nothing to do */
    atomic_store(&a->hdr->attachers[a->att_slot], 0);        /* simulate every attacher crashing */
    CHECK(VarLed_SweepExpired("vle5") == 0);                 /* first sweep starts the grace clock */
    CHECK(region_exists("vle5"));
    usleep(250000);
    CHECK(VarLed_SweepExpired("vle5") == 1);                 /* second sweep frees it */
    CHECK(!region_exists("vle5"));
    VarLed_Detach(a);                                        /* stale handle must not disturb a new region */
    VarLed *b = NULL;
    CHECK(VarLed_Create("vle5", 1 << 20, &b) == VL_OK);
    usleep(300000);
    CHECK(region_exists("vle5"));
    VarLed_Detach(b); VarLed_Destroy("vle5");
}

int main(void) {
    test_keys(); test_attacher_table(); test_no_timeout_persists(); test_idle_expiry_frees_region();
    test_attach_cancels_expiry(); test_dead_attacher_does_not_hold_region();
    test_forked_child_detach_keeps_parent_alive(); test_sweep_expired();
    VL_DONE();
}
