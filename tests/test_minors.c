/* Small correctness fixes: region-name validation, SetPublish syncing existing values,
 * fork-safe snapshot handle. POSIX only (fork). */
#include "vl_test.h"
#include "varled.h"
#include "varled_internal.h"
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>

static void test_region_names(void) {
    char n63[64], n64[65], clash[65];
    memset(n63, 'r', 63); n63[63] = 0; memset(n64, 'r', 64); n64[64] = 0;
    VarLed *v = NULL;
    VarLed_Destroy(n63);
    CHECK(VarLed_Create(n64, 1 << 20, &v) == VL_ERR_ARGS);           /* too long: would be silently truncated */
    CHECK(VarLed_Create(n63, 1 << 20, &v) == VL_OK);
    VarLed_Detach(v);
    memcpy(clash, n63, 63); clash[63] = 'x'; clash[64] = 0;          /* shares its first 63 chars with n63 */
    CHECK(VarLed_Create(clash, 1 << 20, &v) == VL_ERR_ARGS);         /* must not alias the region above */
    CHECK(VarLed_Attach(clash, &v) == VL_ERR_ARGS);
    CHECK(VarLed_Destroy(clash) == VL_ERR_ARGS);
    CHECK(VarLed_SweepExpired(clash) == VL_ERR_ARGS);
    CHECK(VarLed_Create("a/b", 1 << 20, &v) == VL_ERR_ARGS);
    CHECK(VarLed_Create("a\\b", 1 << 20, &v) == VL_ERR_ARGS);
    CHECK(VarLed_Create("", 1 << 20, &v) == VL_ERR_ARGS);
    CHECK(VarLed_Destroy(n63) == VL_OK);
}

static void test_publish_syncs_existing_value(void) {
    VarLed_Destroy("vmn1");
    VarLed *v = NULL; uint16_t a, b, got[8];
    CHECK(VarLed_Create("vmn1", 1 << 20, &v) == VL_OK);
    CHECK(VarLed_Register(v, "x", VL_I64, &a) == VL_OK && VarLed_Register(v, "y", VL_I64, &b) == VL_OK);
    CHECK(VarLed_SetI64(v, a, 7) == VL_OK);                          /* written BEFORE being flagged */
    CHECK(VarLed_DrainDirty(v, got, 8) == 0);
    CHECK(VarLed_SetPublish(v, a, 1) == VL_OK);
    CHECK(VarLed_DrainDirty(v, got, 8) == 1 && got[0] == a);         /* existing value is queued for the bridge */
    CHECK(VarLed_SetPublish(v, b, 1) == VL_OK);
    CHECK(VarLed_DrainDirty(v, got, 8) == 0);                        /* never written: nothing to sync */
    CHECK(VarLed_SetPublish(v, b, 0) == VL_OK);
    CHECK(VarLed_DrainDirty(v, got, 8) == 0);                        /* turning it off queues nothing */
    VarLed_Detach(v); VarLed_Destroy("vmn1");
}

static void test_forked_child_can_detach_snapshotting_handle(void) {
    VarLed_Destroy("vmn2");
    VarLed *v = NULL; CHECK(VarLed_Create("vmn2", 1 << 20, &v) == VL_OK);
    CHECK(VarLed_SnapshotStart(v, "/tmp/vmn2.txt", VL_FMT_TXT, 50) == VL_OK);
    pid_t c = fork();
    if (c == 0) { alarm(3); VarLed_Detach(v); _exit(0); }            /* the child has no snapshot thread */
    int st; waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    VarLed_SnapshotStop(v);                                          /* the parent's thread is unaffected */
    VarLed_Detach(v); VarLed_Destroy("vmn2"); unlink("/tmp/vmn2.txt");
}

int main(void) { test_region_names(); test_publish_syncs_existing_value(); test_forked_child_can_detach_snapshotting_handle(); VL_DONE(); }
