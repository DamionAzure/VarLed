#include "vl_test.h"
#include "varled_internal.h"
#include <string.h>

static VarLed *mk(const char *n) {
    VarLed *v = NULL; VarLed_Destroy(n);
    if (VarLed_Create(n, 1 << 20, &v) != VL_OK) exit(2);
    return v;
}

static void test_dirty_only_published(void) {
    VarLed *v = mk("vld1"); uint16_t a, b; uint16_t out[8];
    VarLed_Register(v, "pub", VL_I64, &a); VarLed_Register(v, "priv", VL_I64, &b);
    CHECK(VarLed_SetPublish(v, a, 1) == VL_OK);
    VarLed_SetI64(v, a, 1); VarLed_SetI64(v, b, 2);
    CHECK(VarLed_DrainDirty(v, out, 8) == 1 && out[0] == a);
    CHECK(VarLed_DrainDirty(v, out, 8) == 0);
    CHECK(VarLed_SetPublish(v, a, 0) == VL_OK);
    VarLed_SetI64(v, a, 3);
    CHECK(VarLed_DrainDirty(v, out, 8) == 0);
    CHECK(VarLed_SetPublish(v, 50, 1) == VL_ERR_RANGE);
    VarLed_Detach(v); VarLed_Destroy("vld1");
}

static void test_dirty_coalesce(void) {
    VarLed *v = mk("vld2"); uint16_t a; uint16_t out[8];
    VarLed_Register(v, "x", VL_I64, &a); VarLed_SetPublish(v, a, 1);
    for (int i = 0; i < 3; i++) VarLed_SetI64(v, a, i);
    CHECK(VarLed_DrainDirty(v, out, 8) == 1 && out[0] == a);
    VarLed_Detach(v); VarLed_Destroy("vld2");
}

static void test_dirty_origin(void) {
    VarLed *v1 = mk("vld3"), *v2 = NULL; uint16_t a, b; VLInfo i1, i2;
    CHECK(VarLed_Attach("vld3", &v2) == VL_OK);
    VarLed_Register(v1, "a", VL_I64, &a); VarLed_Register(v1, "b", VL_F64, &b);
    VarLed_SetPublish(v1, a, 1);
    VarLed_SetI64(v1, a, 1); VarLed_SetF64(v2, b, 2.0);
    CHECK(VarLed_GetInfo(v1, a, &i1) == VL_OK && VarLed_GetInfo(v1, b, &i2) == VL_OK);
    CHECK(i1.origin == VarLed_AttachId(v1) && i2.origin == VarLed_AttachId(v2));
    CHECK(i1.origin != i2.origin);
    CHECK(!strcmp(i1.name, "a") && i1.type == VL_I64 && (i1.flags & 1) && !(i2.flags & 1));
    CHECK(VarLed_GetInfo(v1, 9, &i1) == VL_ERR_RANGE);
    VarLed_Detach(v2); VarLed_Detach(v1); VarLed_Destroy("vld3");
}

static void test_drain_max(void) {
    VarLed *v = mk("vld4"); uint16_t addr[100], out[100]; char nm[16];
    for (int i = 0; i < 100; i++) { snprintf(nm, sizeof nm, "v%d", i); VarLed_Register(v, nm, VL_I64, &addr[i]); VarLed_SetPublish(v, addr[i], 1); VarLed_SetI64(v, addr[i], i); }
    size_t n1 = VarLed_DrainDirty(v, out, 30);
    CHECK(n1 == 30);
    for (int i = 0; i < 30; i++) CHECK(out[i] == i);       /* ascending */
    size_t n2 = VarLed_DrainDirty(v, out, 100);
    CHECK(n2 == 70 && out[0] == 30 && out[69] == 99);       /* rest survived the short drain */
    CHECK(VarLed_DrainDirty(v, out, 100) == 0);
    VarLed_Detach(v); VarLed_Destroy("vld4");
}

int main(void) { test_dirty_only_published(); test_dirty_coalesce(); test_dirty_origin(); test_drain_max(); VL_DONE(); }
