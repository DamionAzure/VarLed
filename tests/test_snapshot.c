#include "vl_test.h"
#include "varled_internal.h"
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

static VarLed *mk(const char *n) {
    VarLed *v = NULL; VarLed_Destroy(n);
    if (VarLed_Create(n, 1 << 20, &v) != VL_OK) exit(2);
    return v;
}
static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    char *b = calloc(1, 65536); size_t n = fread(b, 1, 65535, f); b[n] = 0; fclose(f); return b;
}
static long fsize(const char *path) { struct stat st; return stat(path, &st) ? -1 : (long)st.st_size; }

static void test_snapshot_order(void) {
    VarLed *v = mk("vls1"); uint16_t z, a, m, bb; char path[64];
    snprintf(path, sizeof path, "/tmp/vl_snap_order_%d.txt", getpid());
    VarLed_Register(v, "zeta", VL_I64, &z); VarLed_Register(v, "alpha", VL_F64, &a);
    VarLed_Register(v, "mid", VL_STRING, &m); VarLed_Register(v, "raw", VL_BYTES, &bb);
    VarLed_SetI64(v, z, 42); VarLed_SetF64(v, a, 2.5);
    VarLed_SetBytes(v, m, "he said \"hi\"\n", 13); VarLed_SetBytes(v, bb, "\x01\xab", 2);
    CHECK(VarLed_SnapshotNow(v, path, VL_FMT_TXT) == VL_OK);
    char *t = slurp(path); CHECK(t != NULL);
    if (t) {
        const char *want = "0 zeta Int64 42\n1 alpha Float64 2.5\n2 mid String \"he said \\\"hi\\\"\\n\"\n3 raw Bytes 01ab\n";
        CHECK(strcmp(t, want) == 0);
        if (strcmp(t, want)) fprintf(stderr, "got:\n%s", t);
    }
    free(t); unlink(path); VarLed_Detach(v); VarLed_Destroy("vls1");
}

static void test_snapshot_md(void) {
    VarLed *v = mk("vls2"); uint16_t a; char path[64];
    snprintf(path, sizeof path, "/tmp/vl_snap_md_%d.md", getpid());
    VarLed_Register(v, "n", VL_I64, &a); VarLed_SetI64(v, a, 7);
    CHECK(VarLed_SnapshotNow(v, path, VL_FMT_MD) == VL_OK);
    char *t = slurp(path); CHECK(t != NULL);
    if (t) CHECK(strncmp(t, "| addr | name | type | value |\n|---|---|---|---|\n| 0 | n | Int64 | 7 |\n", 66) == 0);
    free(t); unlink(path); VarLed_Detach(v); VarLed_Destroy("vls2");
}

static void test_snapshot_bounded(void) {
    VarLed *v = mk("vls3"); uint16_t a, s; char path[64];
    snprintf(path, sizeof path, "/tmp/vl_snap_bound_%d.txt", getpid());
    VarLed_Register(v, "n", VL_I64, &a); VarLed_Register(v, "s", VL_STRING, &s);
    CHECK(VarLed_SnapshotStart(v, path, VL_FMT_TXT, 100) == VL_OK);
    for (int i = 0; i < 1000; i++) { VarLed_SetI64(v, a, 1000 + i); VarLed_SetBytes(v, s, "abcdef", 6); }
    usleep(250000); long s1 = fsize(path);
    for (int i = 0; i < 1000; i++) VarLed_SetI64(v, a, 1000 + (i % 900));
    usleep(350000); long s2 = fsize(path);
    VarLed_SnapshotStop(v);
    CHECK(s1 > 0 && s1 == s2);
    char tmp[80]; snprintf(tmp, sizeof tmp, "%s.tmp", path); CHECK(access(tmp, F_OK) != 0);
    unlink(path); VarLed_Detach(v); VarLed_Destroy("vls3");
}

static void test_snapshot_single_owner(void) {
    VarLed *v = mk("vls4"); char path[64], path2[64];
    snprintf(path, sizeof path, "/tmp/vl_snap_own_%d.txt", getpid());
    snprintf(path2, sizeof path2, "/tmp/vl_snap_own2_%d.txt", getpid());
    CHECK(VarLed_SnapshotStart(v, path, VL_FMT_TXT, 100) == VL_OK);
    CHECK(VarLed_SnapshotStart(v, path, VL_FMT_TXT, 100) == VL_ERR_EXISTS);   /* same handle twice */
    pid_t c = fork();
    if (c == 0) { VarLed *q; if (VarLed_Attach("vls4", &q) != VL_OK) _exit(1);
                  _exit(VarLed_SnapshotStart(q, path2, VL_FMT_TXT, 100) == VL_ERR_EXISTS ? 0 : 2); }
    int st; waitpid(c, &st, 0); CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    VarLed_SnapshotStop(v);
    c = fork();
    if (c == 0) { VarLed *q; if (VarLed_Attach("vls4", &q) != VL_OK) _exit(1);
                  int r = VarLed_SnapshotStart(q, path2, VL_FMT_TXT, 100); VarLed_SnapshotStop(q); _exit(r == VL_OK ? 0 : 2); }
    waitpid(c, &st, 0); CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    /* an owner whose process died does not block a new owner */
    pid_t dead = fork(); if (dead == 0) _exit(0); waitpid(dead, &st, 0);
    atomic_store(&v->hdr->snapshot_owner, vl_token_of_pid((uint32_t)dead));
    CHECK(VarLed_SnapshotStart(v, path, VL_FMT_TXT, 100) == VL_OK);
    VarLed_SnapshotStop(v);
    unlink(path); unlink(path2); VarLed_Detach(v); VarLed_Destroy("vls4");
}

/* Names are untrusted input: a name with a newline, '|' or spaces must not forge or split a row. */
static int count_lines(const char *t) { int n = 0; for (; *t; t++) if (*t == '\n') n++; return n; }
static void test_snapshot_hostile_names(void) {
    VarLed *v = mk("vls5"); uint16_t a; char path[64];
    CHECK(VarLed_Register(v, "normal", VL_I64, &a) == VL_OK && VarLed_SetI64(v, a, 1) == VL_OK);
    CHECK(VarLed_Register(v, "evil\n99 forged Int64 7", VL_I64, &a) == VL_OK && VarLed_SetI64(v, a, 2) == VL_OK);
    CHECK(VarLed_Register(v, "pipe|name", VL_I64, &a) == VL_OK && VarLed_SetI64(v, a, 3) == VL_OK);
    CHECK(VarLed_Register(v, "has space", VL_I64, &a) == VL_OK && VarLed_SetI64(v, a, 4) == VL_OK);
    CHECK(VarLed_Register(v, "back\\slash", VL_I64, &a) == VL_OK && VarLed_SetI64(v, a, 5) == VL_OK);
    snprintf(path, sizeof path, "/tmp/vls5.txt");
    CHECK(VarLed_SnapshotNow(v, path, VL_FMT_TXT) == VL_OK);
    char *t = slurp(path);
    CHECK(t && count_lines(t) == 5);                               /* one line per variable, no forged row */
    CHECK(t && strstr(t, "\n99 forged") == NULL);
    CHECK(t && strncmp(t, "0 normal Int64 1\n", 17) == 0);          /* ordinary names are unchanged */
    free(t); remove(path);
    snprintf(path, sizeof path, "/tmp/vls5.md");
    CHECK(VarLed_SnapshotNow(v, path, VL_FMT_MD) == VL_OK);
    t = slurp(path);
    CHECK(t && count_lines(t) == 2 + 5);                           /* header + 5 rows */
    CHECK(t && strstr(t, "pipe|name") == NULL);                    /* a raw '|' would add a column */
    free(t); remove(path);
    VarLed_Detach(v); VarLed_Destroy("vls5");
}

int main(void) { test_snapshot_hostile_names(); test_snapshot_order(); test_snapshot_md(); test_snapshot_bounded(); test_snapshot_single_owner(); VL_DONE(); }
