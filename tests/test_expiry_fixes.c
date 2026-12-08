/* Regression tests for idle expiry (POSIX only: fork/kill).
 *  1. a last attacher that exits WITHOUT VarLed_Detach must still let the region expire
 *  2. ... and so must one that is killed (SIGKILL)
 *  3. destroying a region and creating a new one under the same name during the grace period
 *     must NOT let the old region's reaper delete the new one */
#include "vl_test.h"
#include "varled.h"
#include "varled_internal.h"
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>

static int region_exists(const char *n) {
    size_t sz = 0; void *p = vl_shm_attach(n, &sz);
    if (p) vl_shm_unmap(p, sz);
    return p != NULL;
}
static int gone_within(const char *n, int ms) {
    for (int t = 0; t < ms; t += 20) { if (!region_exists(n)) return 1; usleep(20000); }
    return !region_exists(n);
}

static void test_exit_without_detach(void) {
    VarLed_Destroy("vlx1");
    pid_t c = fork();
    if (c == 0) { VarLed *a; if (VarLed_Create("vlx1", 1 << 20, &a)) _exit(2); VarLed_SetIdleTimeout(a, 200); _exit(0); }
    int st; waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK(gone_within("vlx1", 2500));
    VarLed_Destroy("vlx1");
}

static void test_killed_attacher(void) {
    VarLed_Destroy("vlx2");
    int pfd[2]; CHECK(pipe(pfd) == 0);
    pid_t c = fork();
    if (c == 0) { VarLed *a; if (VarLed_Create("vlx2", 1 << 20, &a)) _exit(2); VarLed_SetIdleTimeout(a, 200);
                  char ok = 1; (void)!write(pfd[1], &ok, 1); pause(); _exit(0); }
    char ok = 0; CHECK(read(pfd[0], &ok, 1) == 1 && ok == 1);
    kill(c, SIGKILL); int st; waitpid(c, &st, 0);
    CHECK(gone_within("vlx2", 2500));
    VarLed_Destroy("vlx2");
    close(pfd[0]); close(pfd[1]);
}

static void test_reaper_does_not_delete_new_region(void) {
    VarLed_Destroy("vlx3");
    VarLed *a = NULL, *b = NULL; uint16_t ad; int64_t x = 0;
    CHECK(VarLed_Create("vlx3", 1 << 20, &a) == VL_OK);
    CHECK(VarLed_SetIdleTimeout(a, 300) == VL_OK);
    VarLed_Detach(a);                                   /* grace period starts, deadline in 300 ms */
    CHECK(VarLed_Destroy("vlx3") == VL_OK);             /* user destroys it ... */
    CHECK(VarLed_Create("vlx3", 1 << 20, &b) == VL_OK); /* ... and makes a NEW one under the same name */
    CHECK(VarLed_Register(b, "k", VL_I64, &ad) == VL_OK && VarLed_SetI64(b, ad, 77) == VL_OK);
    usleep(1200000);                                    /* well past the old region's deadline */
    CHECK(region_exists("vlx3"));                       /* the new region must still be there ... */
    CHECK(VarLed_Lookup(b, "k", &ad) == VL_OK && VarLed_GetI64(b, ad, &x) == VL_OK && x == 77);
    VarLed *c = NULL;
    CHECK(VarLed_Attach("vlx3", &c) == VL_OK);          /* ... and attachable by name */
    VarLed_Detach(c); VarLed_Detach(b);
    VarLed_Destroy("vlx3");
}

/* the helper the reaper/sweep/attach paths use must refuse to remove a replaced region */
static void test_unlink_identity(void) {
    VarLed_Destroy("vlx4");
    VarLed *a = NULL, *b = NULL;
    CHECK(VarLed_Create("vlx4", 1 << 20, &a) == VL_OK);
    VLShmId idA = a->shm_id;
    CHECK(idA.ino != 0 && vl_shm_same("vlx4", &idA));
    CHECK(VarLed_Destroy("vlx4") == VL_OK);
    CHECK(!vl_shm_same("vlx4", &idA));                       /* gone */
    CHECK(VarLed_Create("vlx4", 1 << 20, &b) == VL_OK);
    CHECK(!vl_shm_same("vlx4", &idA));                       /* replaced: a different object */
    CHECK(vl_shm_unlink_if("vlx4", &idA) == -1);             /* must NOT remove the new region */
    CHECK(region_exists("vlx4"));
    VLShmId idB = b->shm_id;
    CHECK(vl_shm_unlink_if("vlx4", &idB) == 0);              /* its own identity does remove it */
    CHECK(!region_exists("vlx4"));
    VarLed_Detach(a); VarLed_Detach(b);
}

int main(void) { test_unlink_identity(); test_exit_without_detach(); test_killed_attacher(); test_reaper_does_not_delete_new_region(); VL_DONE(); }
