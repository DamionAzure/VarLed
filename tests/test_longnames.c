/* Long variable names (ADS ABI 4 compatible): names > 35 chars map to one slot under the ADS short
 * form; a name table in the region keeps the full string to detect hash clashes. */
#include "vl_test.h"
#include "varled.h"
#include "varled_internal.h"
#include <string.h>

static void mk(char *out, size_t n, char c) { memset(out, c, n); out[n] = 0; }

static void test_shorten_matches_ads_form(void) {
    char buf[36], l70[71], l36[37], l35[36];
    mk(l70, 70, 'x'); mk(l36, 36, 'a'); mk(l35, 35, 'a');
    /* golden values computed independently (FNV-1a-64 over the full name, 18 chars + '~' + 16 hex) */
    CHECK(VarLed_ShortenKey(l70, buf) == buf && !strcmp(buf, "xxxxxxxxxxxxxxxxxx~10192746cafa9c8b"));
    CHECK(!strcmp(VarLed_ShortenKey(l36, buf), "aaaaaaaaaaaaaaaaaa~0451f412f44261f7"));
    CHECK(!strcmp(VarLed_ShortenKey(l35, buf), l35));           /* 35 chars: unchanged */
    CHECK(!strcmp(VarLed_ShortenKey("hp", buf), "hp"));
    CHECK(VarLed_ShortenKey(NULL, buf) == NULL && VarLed_ShortenKey("x", NULL) == NULL);
}

static void test_long_names_get_own_slot(void) {
    VarLed_Destroy("vln1");
    VarLed *v = NULL, *w = NULL; uint16_t a, b, c, a2, s35; int64_t x = 0;
    char la[80], lb[80], l35[37], buf[36];
    mk(la, 70, 'x'); memcpy(lb, la, 71); lb[69] = 'y';          /* differ only at char 69 */
    mk(l35, 35, 'q');
    CHECK(VarLed_Create("vln1", 1 << 20, &v) == VL_OK);
    CHECK(VarLed_Register(v, la, VL_I64, &a) == VL_OK);
    CHECK(VarLed_Register(v, lb, VL_I64, &b) == VL_OK && a != b);
    CHECK(VarLed_Register(v, la, VL_I64, &a2) == VL_OK && a2 == a);     /* idempotent */
    CHECK(VarLed_Register(v, la, VL_F64, &c) == VL_ERR_TYPE);
    CHECK(VarLed_Register(v, l35, VL_I64, &s35) == VL_OK);
    CHECK(VarLed_SetI64(v, a, 1) == VL_OK && VarLed_SetI64(v, b, 2) == VL_OK);
    CHECK(VarLed_Lookup(v, la, &c) == VL_OK && c == a);
    CHECK(VarLed_Lookup(v, lb, &c) == VL_OK && c == b);
    CHECK(VarLed_GetI64(v, c, &x) == VL_OK && x == 2);
    mk(l35, 36, 'q');
    CHECK(VarLed_Lookup(v, l35, &c) == VL_ERR_NOT_FOUND);       /* never registered */
    VLInfo info;
    CHECK(VarLed_GetInfo(v, a, &info) == VL_OK && !strcmp(info.name, VarLed_ShortenKey(la, buf)));
    CHECK(VarLed_Attach("vln1", &w) == VL_OK);                  /* a second handle sees the same names */
    CHECK(VarLed_Lookup(w, lb, &c) == VL_OK && c == b);
    /* bad lengths */
    char huge[4200]; mk(huge, 4100, 'z');
    CHECK(VarLed_Register(v, huge, VL_I64, &c) == VL_ERR_ARGS);
    CHECK(VarLed_Register(v, "", VL_I64, &c) == VL_ERR_ARGS);
    mk(huge, 4096, 'z');
    CHECK(VarLed_Register(v, huge, VL_I64, &c) == VL_OK && VarLed_Lookup(v, huge, &a2) == VL_OK && a2 == c);
    VarLed_Detach(w); VarLed_Detach(v); VarLed_Destroy("vln1");
}

/* Plant a raw name-table entry for `full` (optionally claiming a different hash) */
static void plant(VarLed *v, const char *hash_of, const char *full) {
    uint64_t h = vl_name_hash(hash_of);
    uint32_t head = 0, len = (uint32_t)strlen(full);
    CHECK(vl_arena_alloc_chain(v, full, len, &head) == VL_OK);
    VLNameEnt *t = v->names; uint32_t i = (uint32_t)(h & (VL_NAME_BUCKETS - 1));
    while (atomic_load(&t[i].head)) i = (i + 1) & (VL_NAME_BUCKETS - 1);
    t[i].hash = h; t[i].len = len; atomic_store(&t[i].head, head);
}

static void test_clash_and_stale_entry(void) {
    VarLed_Destroy("vln2");
    VarLed *v = NULL; uint16_t a, b; char l1[80], l2[80], l3[80];
    mk(l1, 60, 'k'); mk(l2, 61, 'm'); mk(l3, 62, 'n');
    CHECK(VarLed_Create("vln2", 1 << 20, &v) == VL_OK);
    /* a different full name already owns l1's hash: registering l1 must report the clash */
    plant(v, l1, l2);
    CHECK(VarLed_Register(v, l1, VL_I64, &a) == VL_ERR_NAME_CLASH);
    CHECK(VarLed_Lookup(v, l1, &a) == VL_ERR_NOT_FOUND);
    /* stale entry: name recorded, slot never created (crash between the two steps) is harmless */
    plant(v, l3, l3);
    CHECK(VarLed_Lookup(v, l3, &a) == VL_ERR_NOT_FOUND);
    CHECK(VarLed_Register(v, l3, VL_I64, &a) == VL_OK);
    CHECK(VarLed_Lookup(v, l3, &b) == VL_OK && a == b);
    VarLed_Detach(v); VarLed_Destroy("vln2");
}

static void test_many_long_names(void) {
    VarLed_Destroy("vln3");
    VarLed *v = NULL; char n[64]; uint16_t a, b;
    CHECK(VarLed_Create("vln3", 64 << 20, &v) == VL_OK);
    for (int i = 0; i < 3000; i++) {
        snprintf(n, sizeof n, "a_rather_long_variable_name_for_testing_%06d", i);
        CHECK(VarLed_Register(v, n, VL_I64, &a) == VL_OK);
        CHECK(VarLed_SetI64(v, a, i) == VL_OK);
    }
    int ok = 1;
    for (int i = 0; i < 3000; i++) {
        int64_t x = -1;
        snprintf(n, sizeof n, "a_rather_long_variable_name_for_testing_%06d", i);
        if (VarLed_Lookup(v, n, &b) != VL_OK || VarLed_GetI64(v, b, &x) != VL_OK || x != i) ok = 0;
    }
    CHECK(ok);
    VarLed_Detach(v); VarLed_Destroy("vln3");
}

int main(void) { test_shorten_matches_ads_form(); test_long_names_get_own_slot(); test_clash_and_stale_entry(); test_many_long_names(); VL_DONE(); }
