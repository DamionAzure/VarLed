/* Reclaim must never run while another process is (about to be) writing: a process that attaches
 * while a sole attacher sweeps the arena waits for the sweep, so its fresh chunks are never freed.
 * One process attaches/writes/verifies/detaches in a loop; another keeps forcing reclaims by
 * attaching as the sole attacher with the "a process died" flag set. POSIX only. */
#include "vl_test.h"
#include "varled.h"
#include "varled_internal.h"
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#define ROUNDS 400

static int writer(void) {
    unsigned char buf[4000], back[4000];
    for (int r = 0; r < ROUNDS; r++) {
        VarLed *v; uint16_t a;
        if (VarLed_Attach("vlr1", &v) != VL_OK) return 2;
        if (VarLed_Lookup(v, "b", &a) != VL_OK) return 3;
        for (int i = 0; i < 30; i++) {
            size_t len = 200 + (size_t)((r * 31 + i * 17) % 3000);
            memset(buf, (r + i) & 0xff, len);
            if (VarLed_SetBytes(v, a, buf, len) != VL_OK) return 4;
            size_t got = 0;
            if (VarLed_GetBytes(v, a, back, sizeof back, &got) != VL_OK || got != len || memcmp(buf, back, len)) return 5;
        }
        VarLed_Detach(v);
    }
    return 0;
}

int main(void) {
    VarLed_Destroy("vlr1");
    VarLed *v; uint16_t a;
    CHECK(VarLed_Create("vlr1", 1 << 20, &v) == VL_OK && VarLed_Register(v, "b", VL_BYTES, &a) == VL_OK);
    VarLed_Detach(v);
    pid_t c = fork();
    if (c == 0) { alarm(90); _exit(writer()); }
    for (int i = 0; i < 20000; i++) {
        size_t sz = 0; void *p = vl_shm_attach("vlr1", &sz);
        if (p) { atomic_store(&((VLHeader *)p)->needs_reclaim, 1); vl_shm_unmap(p, sz); }
        VarLed *w = NULL;
        if (VarLed_Attach("vlr1", &w) == VL_OK) VarLed_Detach(w);
        int st; if (waitpid(c, &st, WNOHANG) == c) { CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0); c = -1; break; }
    }
    if (c > 0) { int st; waitpid(c, &st, 0); CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0); }
    VarLed_Destroy("vlr1");
    VL_DONE();
}
