#include "vl_test.h"
#include "varled.h"
#include "varled_internal.h"
#include <unistd.h>
#include <sys/wait.h>

static void test_create_attach(void) {
    VarLed_Destroy("vlr1");
    VarLed *a = NULL, *b = NULL;
    CHECK(VarLed_Create("vlr1", 1 << 20, &a) == VL_OK);
    CHECK(VarLed_Create("vlr1", 1 << 20, &b) == VL_ERR_EXISTS);
    uint16_t ida = VarLed_AttachId(a);
    pid_t c = fork();
    if (c == 0) {
        VarLed *q = NULL;
        int ok = VarLed_Attach("vlr1", &q) == VL_OK && VarLed_AttachId(q) != ida;
        VarLed_Detach(q);
        _exit(ok ? 0 : 1);
    }
    int st = 0; waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    VarLed_Detach(a);
    CHECK(VarLed_Destroy("vlr1") == VL_OK);
}

static void test_attach_missing(void) {
    VarLed *h = NULL;
    VarLed_Destroy("vlr_none");
    CHECK(VarLed_Attach("vlr_none", &h) == VL_ERR_NOT_FOUND);
}

static void test_abi_reject(void) {
    VarLed_Destroy("vlr2");
    VarLed *a = NULL;
    CHECK(VarLed_Create("vlr2", 1 << 20, &a) == VL_OK);
    size_t sz = 0;
    VLHeader *raw = vl_shm_attach("vlr2", &sz);
    CHECK(raw != NULL);
    uint32_t good = raw->abi_version;
    raw->abi_version = good + 1;
    VarLed *h = NULL;
    CHECK(VarLed_Attach("vlr2", &h) == VL_ERR_ABI);
    raw->abi_version = good;
    raw->slot_size = 128;
    CHECK(VarLed_Attach("vlr2", &h) == VL_ERR_ABI);
    raw->slot_size = 64;
    CHECK(VarLed_Attach("vlr2", &h) == VL_OK);
    VarLed_Detach(h);
    vl_shm_unmap(raw, sz);
    VarLed_Detach(a);
    VarLed_Destroy("vlr2");
}

static void test_field_offsets(void) {
    CHECK(VarLed_AbiVersion() == 3);
    CHECK(VarLed_SlotSize() == 64);
    CHECK(VarLed_FieldOffset("seq") == 0);
    CHECK(VarLed_FieldOffset("name") == 8);
    CHECK(VarLed_FieldOffset("type") == 44);
    CHECK(VarLed_FieldOffset("origin") == 46);
    CHECK(VarLed_FieldOffset("inline") == 56);
    CHECK(VarLed_FieldOffset("bogus") == -1);
}

static void test_create_or_attach(void) {
    VarLed_Destroy("vlr2");
    VarLed *a = NULL, *b = NULL; uint16_t ad, bd; int64_t x = 0;
    CHECK(VarLed_CreateOrAttach("vlr2", 1 << 20, &a) == VL_OK);          /* missing -> creates */
    CHECK(VarLed_Register(a, "k", VL_I64, &ad) == VL_OK && VarLed_SetI64(a, ad, 7) == VL_OK);
    CHECK(VarLed_CreateOrAttach("vlr2", 1 << 20, &b) == VL_OK);          /* leftover -> attaches, keeps data */
    CHECK(VarLed_Lookup(b, "k", &bd) == VL_OK && VarLed_GetI64(b, bd, &x) == VL_OK && x == 7);
    CHECK(VarLed_AttachId(a) != VarLed_AttachId(b));
    VarLed_Detach(b); VarLed_Detach(a);
    CHECK(VarLed_CreateOrAttach("vlr2", 1 << 20, &a) == VL_OK);          /* still there after all detached */
    VarLed_Detach(a);
    CHECK(VarLed_Destroy("vlr2") == VL_OK);
}

static void test_header_hot_atomics_isolated(void) {   /* no false sharing between hot counters */
    size_t off[] = {offsetof(VLHeader, change_seq), offsetof(VLHeader, arena_hwm), offsetof(VLHeader, free_head),
                    offsetof(VLHeader, used_count), offsetof(VLHeader, recoveries), offsetof(VLHeader, attach_counter)};
    int n = (int)(sizeof off / sizeof off[0]);
    for (int i = 0; i < n; i++) {
        CHECK(off[i] % 64 == 0);
        for (int j = i + 1; j < n; j++) CHECK((off[i] / 64) != (off[j] / 64));
    }
}

int main(void) { test_header_hot_atomics_isolated(); test_create_attach(); test_create_or_attach(); test_attach_missing(); test_abi_reject(); test_field_offsets(); VL_DONE(); }
