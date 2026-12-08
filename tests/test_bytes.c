#include "vl_test.h"
#include "varled_internal.h"
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static VarLed *mk(const char *n, uint64_t arena) {
    VarLed *v = NULL; VarLed_Destroy(n);
    if (VarLed_Create(n, arena, &v) != VL_OK) exit(2);
    return v;
}

static void test_empty_value(void) {
    VarLed *v = mk("vlb1", 1 << 20); uint16_t a; unsigned char buf[8]; uint64_t len = 77;
    VarLed_Register(v, "s", VL_STRING, &a);
    CHECK(VarLed_SetBytes(v, a, "hello", 5) == VL_OK);
    CHECK(VarLed_SetBytes(v, a, "", 0) == VL_OK);
    CHECK(VarLed_GetBytes(v, a, buf, sizeof buf, &len) == VL_OK && len == 0);
    CHECK(VarLed_SetBytes(v, a, NULL, 0) == VL_OK);
    CHECK(VarLed_SetBytes(v, a, NULL, 3) == VL_ERR_ARGS);
    CHECK(VarLed_SetBytes(v, a, buf, (uint64_t)UINT32_MAX + 1) == VL_ERR_RANGE);
    VarLed_Detach(v); VarLed_Destroy("vlb1");
}

static void test_small_buffer(void) {
    VarLed *v = mk("vlb2", 1 << 20); uint16_t a; char buf[4]; uint64_t len = 0;
    VarLed_Register(v, "s", VL_BYTES, &a);
    CHECK(VarLed_SetBytes(v, a, "0123456789", 10) == VL_OK);
    CHECK(VarLed_GetBytes(v, a, buf, 4, &len) == VL_ERR_BUFSZ);
    CHECK(len == 10);
    char big[16]; CHECK(VarLed_GetBytes(v, a, big, 16, &len) == VL_OK && len == 10 && !memcmp(big, "0123456789", 10));
    VarLed_Detach(v); VarLed_Destroy("vlb2");
}

static void test_wrong_type(void) {
    VarLed *v = mk("vlb3", 1 << 20); uint16_t a; uint64_t len;
    VarLed_Register(v, "n", VL_I64, &a);
    CHECK(VarLed_SetBytes(v, a, "x", 1) == VL_ERR_TYPE);
    CHECK(VarLed_GetBytes(v, a, NULL, 0, &len) == VL_ERR_TYPE);
    VarLed_Detach(v); VarLed_Destroy("vlb3");
}

static void test_large_10mb(void) {
    VarLed *v = mk("vlb4", 64 << 20); uint16_t a; uint64_t len;
    size_t n = 10u << 20; unsigned char *in = malloc(n), *out = malloc(n);
    for (size_t i = 0; i < n; i++) in[i] = (unsigned char)(i * 131 + 3);
    VarLed_Register(v, "big", VL_BYTES, &a);
    CHECK(VarLed_SetBytes(v, a, in, n) == VL_OK);
    CHECK(VarLed_GetBytes(v, a, out, n, &len) == VL_OK && len == n && !memcmp(in, out, n));
    free(in); free(out);
    VarLed_Detach(v); VarLed_Destroy("vlb4");
}

static void test_arena_exhaustion_keeps_old(void) {
    VarLed *v = mk("vlb5", 1 << 20); uint16_t a; uint64_t len; char out[32];
    VarLed_Register(v, "s", VL_STRING, &a);
    CHECK(VarLed_SetBytes(v, a, "old-value", 9) == VL_OK);
    unsigned char *huge = calloc(1, 2 << 20);
    CHECK(VarLed_SetBytes(v, a, huge, 2 << 20) == VL_ERR_ARENA_FULL);
    CHECK(VarLed_GetBytes(v, a, out, sizeof out, &len) == VL_OK && len == 9 && !memcmp(out, "old-value", 9));
    unsigned char *fit = calloc(1, 900 * 1024);          /* no chunks leaked by the failure */
    CHECK(VarLed_SetBytes(v, a, fit, 900 * 1024) == VL_OK);
    free(huge); free(fit);
    VarLed_Detach(v); VarLed_Destroy("vlb5");
}

static void test_concurrent_uniform(void) {
    VarLed *v = mk("vlb6", 32 << 20); uint16_t a, stop;
    VarLed_Register(v, "s", VL_BYTES, &a); VarLed_Register(v, "stop", VL_I64, &stop);
    VarLed_SetBytes(v, a, "\x01", 1);
    pid_t writer = fork();
    if (writer == 0) {
        VarLed *q; if (VarLed_Attach("vlb6", &q) != VL_OK) _exit(1);
        unsigned char *b = malloc(5001);
        for (int round = 0; round < 6; round++)
            for (uint32_t len = 1; len <= 5000; len++) {
                memset(b, (int)(len % 250) + 1, len);
                if (VarLed_SetBytes(q, a, b, len) != VL_OK) _exit(2);
            }
        _exit(0);
    }
    pid_t readers[3];
    for (int r = 0; r < 3; r++) if ((readers[r] = fork()) == 0) {
        VarLed *q; if (VarLed_Attach("vlb6", &q) != VL_OK) _exit(1);
        unsigned char *b = malloc(6000); int64_t s = 0; long bad = 0;
        while (!s) {
            uint64_t len = 0;
            int rc = VarLed_GetBytes(q, a, b, 6000, &len);
            if (rc != VL_OK || len == 0) { bad++; }
            else { unsigned char want = (unsigned char)(len % 250) + 1;
                   for (uint64_t i = 0; i < len; i++) if (b[i] != want) { bad++; break; } }
            VarLed_GetI64(q, stop, &s);
        }
        _exit(bad ? 3 : 0);
    }
    int st; waitpid(writer, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    VarLed_SetI64(v, stop, 1);
    for (int r = 0; r < 3; r++) { waitpid(readers[r], &st, 0); CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0); }
    /* every superseded chain was freed: only the live value's chunks remain in use */
    uint64_t freec = 0, idx = atomic_load(&v->hdr->free_head) & 0xFFFFFFFFu;
    while (idx && freec < 10000000) { freec++; idx = atomic_load((_Atomic uint32_t *)(v->arena + (size_t)idx * VL_CHUNK_SIZE)); }
    uint32_t livelen = atomic_load(&v->slots[a].len);
    CHECK(freec + (livelen + 59) / 60 == atomic_load(&v->hdr->arena_hwm) - 1);
    VarLed_Detach(v); VarLed_Destroy("vlb6");
}

static void test_len_near_uint32_max(void) {   /* nchunks() must not wrap */
    VarLed *v = mk("vlb7", 1 << 20); uint16_t a; uint64_t len = 0; char small[8] = "12345678";
    VarLed_Register(v, "s", VL_BYTES, &a);
    CHECK(VarLed_SetBytes(v, a, "ok", 2) == VL_OK);
    uint64_t bad[] = {UINT32_MAX, UINT32_MAX - 30, UINT32_MAX - 58, UINT32_MAX - 59};
    for (int i = 0; i < 4; i++) CHECK(VarLed_SetBytes(v, a, small, bad[i]) == VL_ERR_ARENA_FULL);
    CHECK(VarLed_GetBytes(v, a, small, 8, &len) == VL_OK && len == 2 && !memcmp(small, "ok", 2));
    VarLed_Detach(v); VarLed_Destroy("vlb7");
}

int main(void) {
    test_len_near_uint32_max();
    test_empty_value(); test_small_buffer(); test_wrong_type(); test_large_10mb();
    test_arena_exhaustion_keeps_old(); test_concurrent_uniform(); VL_DONE();
}
