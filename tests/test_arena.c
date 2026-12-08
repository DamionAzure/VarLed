#include "vl_test.h"
#include "varled_internal.h"
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static VarLed *mk(const char *n, uint64_t arena) {
    VarLed *v = NULL; VarLed_Destroy(n);
    if (VarLed_Create(n, arena, &v) != VL_OK) { fprintf(stderr, "create failed\n"); exit(2); }
    return v;
}
static void fill(unsigned char *b, size_t n) { for (size_t i = 0; i < n; i++) b[i] = (unsigned char)(i * 31 + 7); }

static void test_chain_roundtrip(void) {
    VarLed *v = mk("vla1", 64 << 20);
    size_t lens[] = {1, 59, 60, 61, 1000000};
    for (int k = 0; k < 5; k++) {
        size_t n = lens[k];
        unsigned char *in = malloc(n), *out = malloc(n);
        fill(in, n);
        uint32_t head = 0;
        CHECK(vl_arena_alloc_chain(v, in, (uint32_t)n, &head) == VL_OK);
        CHECK(head != 0);
        memset(out, 0, n);
        CHECK(vl_arena_read_chain(v, head, (uint32_t)n, out) == VL_OK);
        CHECK(memcmp(in, out, n) == 0);
        vl_arena_free_chain(v, head, (uint32_t)n);
        free(in); free(out);
    }
    uint32_t h = 99;
    CHECK(vl_arena_alloc_chain(v, "", 0, &h) == VL_OK && h == 0);
    VarLed_Detach(v); VarLed_Destroy("vla1");
}

static void test_free_reuse(void) {
    VarLed *v = mk("vla2", 1 << 20);
    unsigned char buf[100]; fill(buf, sizeof buf);
    uint64_t hwm_after_first = 0;
    for (int i = 0; i < 1000; i++) {
        uint32_t h; CHECK(vl_arena_alloc_chain(v, buf, sizeof buf, &h) == VL_OK);
        vl_arena_free_chain(v, h, sizeof buf);
        if (i == 0) hwm_after_first = atomic_load(&v->hdr->arena_hwm);
    }
    CHECK(atomic_load(&v->hdr->arena_hwm) == hwm_after_first);
    VarLed_Detach(v); VarLed_Destroy("vla2");
}

static void test_arena_full(void) {
    VarLed *v = mk("vla3", 1 << 20);
    uint64_t cap = v->hdr->arena_chunks - 1;
    uint32_t *heads = malloc(sizeof(uint32_t) * (cap + 2));
    uint64_t n = 0; int r;
    while ((r = vl_arena_alloc_chain(v, "x", 1, &heads[n])) == VL_OK) n++;
    CHECK(r == VL_ERR_ARENA_FULL);
    CHECK(n == cap);
    for (uint64_t i = 0; i < n; i++) vl_arena_free_chain(v, heads[i], 1);
    uint32_t h; CHECK(vl_arena_alloc_chain(v, "x", 1, &h) == VL_OK);
    /* multi-chunk request that cannot fit must fail and not leak chunks */
    vl_arena_free_chain(v, h, 1);
    unsigned char *big = calloc(1, (size_t)(cap + 5) * 60);
    CHECK(vl_arena_alloc_chain(v, big, (uint32_t)((cap + 5) * 60), &h) == VL_ERR_ARENA_FULL);
    n = 0; while (vl_arena_alloc_chain(v, "x", 1, &heads[n]) == VL_OK) n++;
    CHECK(n == cap);
    free(big); free(heads);
    VarLed_Detach(v); VarLed_Destroy("vla3");
}

static void test_bad_index(void) {
    VarLed *v = mk("vla4", 1 << 20);
    unsigned char out[200];
    uint64_t hwm = atomic_load(&v->hdr->arena_hwm);
    CHECK(vl_arena_read_chain(v, (uint32_t)(hwm + 5), 10, out) == VL_ERR_TORN);
    CHECK(vl_arena_read_chain(v, 0, 10, out) == VL_ERR_TORN);
    CHECK(vl_arena_read_chain(v, 0xFFFFFFFFu, 10, out) == VL_ERR_TORN);
    unsigned char in[200]; fill(in, 200);
    uint32_t h; CHECK(vl_arena_alloc_chain(v, in, 200, &h) == VL_OK);
    atomic_store((_Atomic uint32_t *)(v->arena + (size_t)h * VL_CHUNK_SIZE), 0xFFFFFFF0u); /* corrupt link */
    CHECK(vl_arena_read_chain(v, h, 200, out) == VL_ERR_TORN);
    VarLed_Detach(v); VarLed_Destroy("vla4");
}

static void test_concurrent_alloc(void) {
    VarLed *v = mk("vla5", 8 << 20);
    for (int p = 0; p < 4; p++) {
        if (fork() == 0) {
            VarLed *q; if (VarLed_Attach("vla5", &q) != VL_OK) _exit(1);
            unsigned char b[10] = "abcdefghi";
            for (int i = 0; i < 100000; i++) {
                uint32_t h; if (vl_arena_alloc_chain(q, b, 10, &h) != VL_OK) _exit(2);
                vl_arena_free_chain(q, h, 10);
            }
            _exit(0);
        }
    }
    int bad = 0, st;
    while (wait(&st) > 0) if (!WIFEXITED(st) || WEXITSTATUS(st)) bad++;
    CHECK(bad == 0);
    uint64_t free_count = 0, idx = atomic_load(&v->hdr->free_head) & 0xFFFFFFFFu;
    while (idx && free_count < 1000000) {
        free_count++;
        idx = atomic_load((_Atomic uint32_t *)(v->arena + (size_t)idx * VL_CHUNK_SIZE));
    }
    CHECK(free_count == atomic_load(&v->hdr->arena_hwm) - 1);
    VarLed_Detach(v); VarLed_Destroy("vla5");
}

int main(void) {
    test_chain_roundtrip(); test_free_reuse(); test_arena_full();
    test_bad_index(); test_concurrent_alloc(); VL_DONE();
}
