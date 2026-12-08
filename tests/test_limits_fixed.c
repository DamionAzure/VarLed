/* Regression tests for the limits found in audit round 2 (POSIX: fork/kill).
 *  1. arena chunks leaked by writers killed mid-write are reclaimed
 *  2. at most one idle-expiry janitor runs per region, however many callers ask for one
 *  3. a holder in a foreign PID namespace is never mistaken for dead */
#include "vl_test.h"
#include "varled.h"
#include "varled_internal.h"
#include <unistd.h>
#include <signal.h>
#include <dirent.h>
#include <string.h>
#include <sys/wait.h>

static uint64_t free_chunks(VarLed *v) {
    uint64_t n = 0; uint32_t i = (uint32_t)atomic_load(&v->hdr->free_head);
    while (i && n < 100000000) { n++; i = atomic_load((_Atomic uint32_t *)(v->arena + (size_t)i * VL_CHUNK_SIZE)); }
    return n + (v->hdr->arena_chunks - atomic_load(&v->hdr->arena_hwm));
}

static void test_reclaim_after_killed_writers(void) {
    VarLed_Destroy("vll1");
    VarLed *v = NULL, *w = NULL; uint16_t a;
    CHECK(VarLed_Create("vll1", 1 << 20, &v) == VL_OK);
    CHECK(VarLed_Register(v, "a", VL_BYTES, &a) == VL_OK);
    uint64_t before = free_chunks(v);
    VarLed_Detach(v);                                     /* nobody attached: the creator is not a writer */
    pid_t ps[4];
    for (int p = 0; p < 4; p++) if ((ps[p] = fork()) == 0) {
        VarLed *c; if (VarLed_Attach("vll1", &c)) _exit(2); uint16_t x; VarLed_Lookup(c, "a", &x);
        static char big[20000]; for (;;) VarLed_SetBytes(c, x, big, sizeof big);
    }
    usleep(300000);
    for (int p = 0; p < 4; p++) kill(ps[p], SIGKILL);
    for (int p = 0; p < 4; p++) waitpid(ps[p], NULL, 0);
    CHECK(VarLed_Attach("vll1", &w) == VL_OK);            /* sole live attacher: the leak is reclaimed on attach */
    CHECK(VarLed_Lookup(w, "a", &a) == VL_OK && VarLed_SetBytes(w, a, "", 0) == VL_OK);
    uint64_t after = free_chunks(w);
    printf("   (free chunks before=%lu after killed writers + re-attach=%lu)\n", (unsigned long)before, (unsigned long)after);
    CHECK(after + 1 >= before && after <= before + 1);
    /* explicit API */
    VarLed *x = NULL; uint64_t freed = 123;
    CHECK(VarLed_Attach("vll1", &x) == VL_OK);
    CHECK(VarLed_ReclaimLeaks(w, &freed) == VL_ERR_BUSY);  /* someone else is attached: refuse */
    VarLed_Detach(x);
    CHECK(VarLed_ReclaimLeaks(w, &freed) == VL_OK && freed == 0);
    VarLed_Detach(w); VarLed_Destroy("vll1");
}

static int count_janitors(void) {                          /* orphaned (ppid 1) non-zombie copies of this binary */
    int n = 0; DIR *d = opendir("/proc"); struct dirent *e; char path[300], buf[512];
    char me[64]; snprintf(me, sizeof me, "test_limits_fix");   /* comm is truncated to 15 chars */
    while (d && (e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%s/stat", e->d_name);
        FILE *f = fopen(path, "r"); if (!f) continue;
        size_t k = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[k] = 0;
        char *rp = strrchr(buf, ')'); if (!rp || !strstr(buf, me)) continue;
        char st; long ppid; if (sscanf(rp + 2, "%c %ld", &st, &ppid) == 2 && ppid == 1 && st != 'Z') n++;
    }
    if (d) closedir(d);
    return n;
}
static void test_single_janitor(void) {
    VarLed_Destroy("vll2");
    VarLed *v = NULL; CHECK(VarLed_Create("vll2", 1 << 20, &v) == VL_OK);
    CHECK(VarLed_SetIdleTimeout(v, 60000) == VL_OK);
    pid_t ps[12];
    for (int i = 0; i < 12; i++) if ((ps[i] = fork()) == 0) {
        VarLed *c; if (VarLed_Attach("vll2", &c)) _exit(2);
        VarLed_SetIdleTimeout(c, 60000); usleep(1500000); _exit(0);
    }
    usleep(900000);
    int n = count_janitors();
    printf("   (13 callers of SetIdleTimeout -> %d janitor process(es))\n", n);
    CHECK(n == 1);
    for (int i = 0; i < 12; i++) waitpid(ps[i], NULL, 0);
    VarLed_SetIdleTimeout(v, 0); VarLed_Detach(v); VarLed_Destroy("vll2");
    usleep(400000);
    CHECK(count_janitors() == 0);                          /* it leaves once the region is destroyed */
}

static void test_foreign_pidns_holder_is_not_dead(void) {
    /* forge an attacher entry that claims to live in another PID namespace and whose pid does not
     * exist here: it must count as alive (we cannot tell), so the region is not reaped under it */
    VarLed_Destroy("vll3");
    VarLed *v = NULL; CHECK(VarLed_Create("vll3", 1 << 20, &v) == VL_OK);
    VarLed_SetIdleTimeout(v, 100);
    uint32_t mine = (uint32_t)(atomic_load(&v->hdr->attachers[v->att_slot]) >> 32);
    uint64_t foreign = ((uint64_t)(mine ? mine + 1 : 0x1234) << 32) | 4000000u;   /* pid that is not alive */
    atomic_store(&v->hdr->attachers[5], foreign);
    VarLed_Detach(v);                                       /* our own slot goes; only the foreign one is left */
    usleep(1200000);
    VarLed *w = NULL; int rc = VarLed_Attach("vll3", &w);
    if (mine == 0) fprintf(stderr, "SKIP foreign-pidns: namespace id unavailable here\n");
    else CHECK(rc == VL_OK);                                /* region must survive a foreign holder */
    if (rc == VL_OK) { atomic_store(&w->hdr->attachers[5], 0); VarLed_SetIdleTimeout(w, 0); VarLed_Detach(w); }
    VarLed_Destroy("vll3");
}

int main(void) { test_reclaim_after_killed_writers(); test_single_janitor(); test_foreign_pidns_holder_is_not_dead(); VL_DONE(); }
