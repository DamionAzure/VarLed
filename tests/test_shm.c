#include "vl_test.h"
#include "varled_internal.h"
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static long rss_kb(void) {
    FILE *f = fopen("/proc/self/status", "r"); char l[256]; long v = -1;
    while (f && fgets(l, sizeof l, f)) if (!strncmp(l, "VmRSS:", 6)) { v = atol(l + 6); break; }
    if (f) fclose(f);
    return v;
}

static void test_shm_roundtrip(void) {
    const size_t R = (size_t)1 << 30;
    vl_shm_unlink("vltest1");
    long before = rss_kb();
    int err = 0;
    unsigned char *p = vl_shm_create("vltest1", R, &err);
    CHECK(p != NULL);
    if (!p) return;
    p[0] = 0xAB; p[R / 2] = 0xAB;
    CHECK(rss_kb() - before < 8 * 1024);           /* sparse, not pre-touched */
    pid_t c = fork();
    if (c == 0) {
        size_t sz = 0;
        unsigned char *q = vl_shm_attach("vltest1", &sz);
        int ok = q && sz == R && q[0] == 0xAB && q[R / 2] == 0xAB;
        _exit(ok ? 0 : 1);
    }
    int st = 0; waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    vl_shm_unmap(p, R);
    CHECK(vl_shm_unlink("vltest1") == 0);
}

static void test_shm_create_twice(void) {
    vl_shm_unlink("vltest2");
    int err = 0;
    void *a = vl_shm_create("vltest2", 1 << 20, &err);
    CHECK(a != NULL);
    err = 0;
    void *b = vl_shm_create("vltest2", 1 << 20, &err);
    CHECK(b == NULL);
    CHECK(err == VL_ERR_EXISTS);
    vl_shm_unmap(a, 1 << 20);
    vl_shm_unlink("vltest2");
}

int main(void) { test_shm_roundtrip(); test_shm_create_twice(); VL_DONE(); }
