#include "vl_test.h"
#include "varled_internal.h"
#include <math.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static VarLed *mk(const char *n) {
    VarLed *v = NULL; VarLed_Destroy(n);
    if (VarLed_Create(n, 1 << 20, &v) != VL_OK) exit(2);
    return v;
}

static void test_register_idempotent(void) {
    VarLed *v = mk("vlv1"); uint16_t a = 9, b = 9, c = 9;
    CHECK(VarLed_Register(v, "boss_hp", VL_I64, &a) == VL_OK);
    CHECK(VarLed_Register(v, "boss_hp", VL_I64, &b) == VL_OK);
    CHECK(VarLed_Register(v, "other", VL_F64, &c) == VL_OK);
    CHECK(a == b && a == 0 && c == 1);
    uint16_t l = 0;
    CHECK(VarLed_Lookup(v, "other", &l) == VL_OK && l == 1);
    CHECK(VarLed_Lookup(v, "missing", &l) == VL_ERR_NOT_FOUND);
    VarLed_Detach(v); VarLed_Destroy("vlv1");
}

static void test_register_type_conflict(void) {
    VarLed *v = mk("vlv2"); uint16_t a;
    CHECK(VarLed_Register(v, "x", VL_I64, &a) == VL_OK);
    CHECK(VarLed_Register(v, "x", VL_F64, &a) == VL_ERR_TYPE);
    CHECK(VarLed_SetF64(v, a, 1.0) == VL_ERR_TYPE);
    int64_t i; double d;
    CHECK(VarLed_GetF64(v, a, &d) == VL_ERR_TYPE);
    CHECK(VarLed_SetI64(v, 5, 1) == VL_ERR_RANGE);
    CHECK(VarLed_GetI64(v, 5, &i) == VL_ERR_RANGE);
    VarLed_Detach(v); VarLed_Destroy("vlv2");
}

static void test_name_limits(void) {
    VarLed *v = mk("vlv3"); uint16_t a;
    char n35[36], n36[37];
    memset(n35, 'a', 35); n35[35] = 0;
    memset(n36, 'a', 36); n36[36] = 0;
    CHECK(VarLed_Register(v, n35, VL_I64, &a) == VL_OK);
    CHECK(VarLed_Register(v, n36, VL_I64, &a) == VL_OK);     /* ADS ABI 4: longer names take one slot (see test_longnames) */
    CHECK(VarLed_Register(v, "", VL_I64, &a) == VL_ERR_ARGS);
    CHECK(VarLed_Register(v, NULL, VL_I64, &a) == VL_ERR_ARGS);
    CHECK(VarLed_Register(v, "ok", 99, &a) == VL_ERR_ARGS);
    CHECK(v->hdr->used_count == 2);   /* the 35- and 36-char names; the bad ones allocated nothing */
    VarLed_Detach(v); VarLed_Destroy("vlv3");
}

static void test_full(void) {
    VarLed *v = mk("vlv4"); uint16_t a; char nm[32];
    for (int i = 0; i < VL_ADDR_COUNT; i++) {
        snprintf(nm, sizeof nm, "n%d", i);
        if (VarLed_Register(v, nm, VL_I64, &a) != VL_OK || a != i) { CHECK(0); break; }
    }
    CHECK(VarLed_Register(v, "one_too_many", VL_I64, &a) == VL_ERR_FULL);
    CHECK(VarLed_Register(v, "n77", VL_I64, &a) == VL_OK && a == 77);  /* existing still resolves */
    VarLed_Detach(v); VarLed_Destroy("vlv4");
}

static void test_i64_f64_roundtrip(void) {
    VarLed *v = mk("vlv5"); uint16_t i, f; int64_t x; double d;
    VarLed_Register(v, "i", VL_I64, &i); VarLed_Register(v, "f", VL_F64, &f);
    int64_t vals[] = {INT64_MIN, INT64_MAX, 0, -1};
    for (int k = 0; k < 4; k++) { CHECK(VarLed_SetI64(v, i, vals[k]) == VL_OK); CHECK(VarLed_GetI64(v, i, &x) == VL_OK && x == vals[k]); }
    CHECK(VarLed_SetF64(v, f, -0.0) == VL_OK); VarLed_GetF64(v, f, &d);
    CHECK(d == 0.0 && signbit(d));
    uint64_t nanbits = 0x7FF8DEADBEEF0001ULL, got; double nd; memcpy(&nd, &nanbits, 8);
    CHECK(VarLed_SetF64(v, f, nd) == VL_OK); VarLed_GetF64(v, f, &d);
    memcpy(&got, &d, 8); CHECK(got == nanbits);
    VarLed_Detach(v); VarLed_Destroy("vlv5");
}

static void test_register_race(void) {
    VarLed *v = mk("vlv6");
    for (int p = 0; p < 8; p++) if (fork() == 0) {
        VarLed *q; uint16_t a = 99;
        if (VarLed_Attach("vlv6", &q) != VL_OK) _exit(1);
        _exit(VarLed_Register(q, "shared", VL_I64, &a) == VL_OK && a == 0 ? 0 : 2);
    }
    int bad = 0, st; while (wait(&st) > 0) if (!WIFEXITED(st) || WEXITSTATUS(st)) bad++;
    CHECK(bad == 0);
    CHECK(v->hdr->used_count == 1);
    VarLed_Detach(v); VarLed_Destroy("vlv6");
}

#define WRITERS 4
#define PER 50000
static void test_multiwriter_no_tear(void) {
    VarLed *v = mk("vlv7"); uint16_t a; VarLed_Register(v, "w", VL_I64, &a);
    for (int p = 0; p < WRITERS; p++) if (fork() == 0) {
        VarLed *q; if (VarLed_Attach("vlv7", &q) != VL_OK) _exit(1);
        int64_t pat = (int64_t)((p + 1) * 0x1111111111111111LL);
        for (int i = 0; i < PER; i++) if (VarLed_SetI64(q, a, pat) != VL_OK) _exit(2);
        _exit(0);
    }
    int seen_bad = 0, running = WRITERS;
    while (running > 0) {
        int64_t x; VarLed_GetI64(v, a, &x);
        int ok = 0; for (int p = 1; p <= WRITERS; p++) if (x == (int64_t)(p * 0x1111111111111111LL)) ok = 1;
        if (!ok && x != 0) seen_bad++;
        int st; pid_t r = waitpid(-1, &st, WNOHANG);
        if (r > 0) { running--; if (!WIFEXITED(st) || WEXITSTATUS(st)) seen_bad++; }
    }
    CHECK(seen_bad == 0);
    CHECK(atomic_load(&v->slots[a].seq) == 2ULL * WRITERS * PER);  /* exactly one CAS cycle per write */
    VarLed_Detach(v); VarLed_Destroy("vlv7");
}

static void test_registry_lock_dead_owner(void) {   /* a crashed lock holder must not wedge Register */
    VarLed *v = mk("vlv8"); uint16_t a; int st;
    pid_t dead = fork(); if (dead == 0) _exit(0); waitpid(dead, &st, 0);
    atomic_store(&v->hdr->reg_owner, vl_token_of_pid((uint32_t)dead));
    CHECK(VarLed_Register(v, "after_crash", VL_I64, &a) == VL_OK && a == 0);
    CHECK(atomic_load(&v->hdr->reg_owner) == 0);          /* released after use */
    VarLed_Detach(v); VarLed_Destroy("vlv8");
}

static void test_registry_lock_live_owner_blocks(void) {   /* a LIVE (merely slow) holder is never stolen from */
    VarLed *v = mk("vlv9");
    pid_t holder = fork(); if (holder == 0) { sleep(30); _exit(0); }
    atomic_store(&v->hdr->reg_owner, vl_token_of_pid((uint32_t)holder));
    pid_t c = fork();
    if (c == 0) { VarLed *q; uint16_t a; if (VarLed_Attach("vlv9", &q) != VL_OK) _exit(1);
                  alarm(1); VarLed_Register(q, "x", VL_I64, &a); _exit(0); }
    int st; waitpid(c, &st, 0);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGALRM);       /* still blocked after 1 s */
    kill(holder, SIGKILL); waitpid(holder, &st, 0);
    VarLed_Detach(v); VarLed_Destroy("vlv9");
}

int main(void) {
    test_registry_lock_dead_owner(); test_registry_lock_live_owner_blocks();
    test_register_idempotent(); test_register_type_conflict(); test_name_limits();
    test_i64_f64_roundtrip(); test_register_race(); test_multiwriter_no_tear(); test_full();
    VL_DONE();
}
