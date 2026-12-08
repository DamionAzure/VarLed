#include "vl_test.h"
#include "varled_internal.h"
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

static void test_kill_mid_write(void) {
    VarLed *v = NULL; VarLed_Destroy("vlc1");
    CHECK(VarLed_Create("vlc1", 1 << 20, &v) == VL_OK);
    uint16_t a; VarLed_Register(v, "x", VL_I64, &a);
    CHECK(VarLed_SetI64(v, a, 111) == VL_OK);
    pid_t c = fork();
    if (c == 0) {
        setenv("VARLED_TEST_STALL_MS", "30000", 1);   /* stall between odd store and final bump */
        VarLed *q; if (VarLed_Attach("vlc1", &q) != VL_OK) _exit(1);
        VarLed_SetI64(q, a, 222);
        _exit(0);
    }
    double t0 = now_ms();
    while (!(atomic_load(&v->slots[a].seq) & 1) && now_ms() - t0 < 5000) usleep(1000);
    CHECK(atomic_load(&v->slots[a].seq) & 1);          /* child is stuck mid-write */
    kill(c, SIGKILL); int st; waitpid(c, &st, 0);

    int64_t x = 0; double t1 = now_ms();
    CHECK(VarLed_GetI64(v, a, &x) == VL_ERR_TORN);
    CHECK(now_ms() - t1 < 200);
    CHECK(atomic_load(&v->hdr->recoveries) == 1);
    CHECK(VarLed_SetI64(v, a, 333) == VL_OK);
    CHECK(VarLed_GetI64(v, a, &x) == VL_OK && x == 333);
    CHECK(!(atomic_load(&v->slots[a].seq) & 1));
    VarLed_Detach(v); VarLed_Destroy("vlc1");
}

static void test_writer_recovers_stuck_slot(void) {   /* a SET (not a GET) is first to hit the dead slot */
    VarLed *v = NULL; VarLed_Destroy("vlc2");
    CHECK(VarLed_Create("vlc2", 1 << 20, &v) == VL_OK);
    uint16_t a; VarLed_Register(v, "x", VL_I64, &a);
    atomic_store(&v->slots[a].seq, 7);                 /* simulate a writer that died holding odd seq */
    double t0 = now_ms();
    CHECK(VarLed_SetI64(v, a, 5) == VL_OK);
    CHECK(now_ms() - t0 < 300);
    int64_t x; CHECK(VarLed_GetI64(v, a, &x) == VL_OK && x == 5);
    VarLed_Detach(v); VarLed_Destroy("vlc2");
}

static void test_stale_writer_keeps_torn(void) {   /* a writer recovered while merely slow must not undo recovery */
    VarLed *v = NULL; VarLed_Destroy("vlc3");
    CHECK(VarLed_Create("vlc3", 1 << 20, &v) == VL_OK);
    uint16_t a; VarLed_Register(v, "x", VL_I64, &a);
    VarLed_SetI64(v, a, 1);
    pid_t c = fork();
    if (c == 0) {
        setenv("VARLED_TEST_STALL_MS", "400", 1);        /* slow, not dead */
        VarLed *q; if (VarLed_Attach("vlc3", &q) != VL_OK) _exit(1);
        VarLed_SetI64(q, a, 222);
        _exit(0);
    }
    double t0 = now_ms();
    while (!(atomic_load(&v->slots[a].seq) & 1) && now_ms() - t0 < 5000) usleep(1000);
    int64_t x;
    CHECK(VarLed_GetI64(v, a, &x) == VL_ERR_TORN);       /* recovers the slot after 50 ms */
    uint64_t cs = atomic_load(&v->hdr->change_seq);
    int st; waitpid(c, &st, 0);                          /* the slow writer now resumes and finishes */
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK(VarLed_GetI64(v, a, &x) == VL_ERR_TORN);       /* its void write must not clear TORN */
    CHECK(atomic_load(&v->hdr->change_seq) == cs);       /* ...nor count as a change */
    CHECK(VarLed_SetI64(v, a, 5) == VL_OK && VarLed_GetI64(v, a, &x) == VL_OK && x == 5);
    VarLed_Detach(v); VarLed_Destroy("vlc3");
}

int main(void) { test_stale_writer_keeps_torn(); test_kill_mid_write(); test_writer_recovers_stuck_slot(); VL_DONE(); }
