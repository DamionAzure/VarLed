/* Crash injection for the reclaim sweep: a child loops VarLed_ReclaimLeaks as the sole attacher and is
 * SIGKILLed at a random moment (often mid-sweep). After every kill a fresh attach must (a) not hang,
 * (b) leave every variable's content intact, (c) leave the region ACTIVE, and (d) hand out chunks that
 * never alias live data (new writes verified together with the old ones). POSIX only. */
#include "vl_test.h"
#include "varled.h"
#include "varled_internal.h"
#include <unistd.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <sys/mman.h>
#define NV 3000
static uint16_t addr[NV + 600]; static uint32_t len_of[NV + 600]; static int gen_of[NV + 600];
static uint32_t plen(int i) { return 20 + (uint32_t)((i * 37) % 400); }
static void fillbuf(unsigned char *b, int i, uint32_t n, int gen) { for (uint32_t k = 0; k < n; k++) b[k] = (unsigned char)(i * 31 + k + gen); }
static int verify(VarLed *v, int count) {
    static unsigned char got[1024], want[1024]; int bad = 0;
    for (int i = 0; i < count; i++) {
        uint64_t n = 0;
        if (VarLed_GetBytes(v, addr[i], got, sizeof got, &n) != VL_OK || n != len_of[i]) { bad++; continue; }
        fillbuf(want, i, len_of[i], gen_of[i]);
        if (memcmp(got, want, n)) bad++;
    }
    return bad;
}
int main(void) {
    alarm(150);                                       /* a hang is a failure, not a stuck CI job */
    const char *nm = "vlrc"; VarLed_Destroy(nm);
    VarLed *v; CHECK(VarLed_Create(nm, 8u << 20, &v) == VL_OK);
    static unsigned char buf[1024];
    for (int i = 0; i < NV; i++) {
        char name[32]; snprintf(name, sizeof name, "v%d", i);
        len_of[i] = plen(i);
        if (VarLed_Register(v, name, VL_BYTES, &addr[i]) != VL_OK) { CHECK(0); return 1; }
        fillbuf(buf, i, len_of[i], 0); CHECK(VarLed_SetBytes(v, addr[i], buf, len_of[i]) == VL_OK);
    }
    VarLed_Detach(v);
    int mid_sweep = 0, killed_in_sweep = 0, recovered_flag = 0, total_bad = 0, nextra = 0;
    srand(5);
    for (int round = 0; round < 120; round++) {
        pid_t c = fork();
        if (c == 0) { VarLed *k; if (VarLed_Attach(nm, &k)) _exit(2); for (;;) VarLed_ReclaimLeaks(k, NULL); }
        usleep(1000 + (rand() % 9000));               /* random point inside a sweep or between sweeps */
        kill(c, SIGKILL); waitpid(c, NULL, 0);
        {   /* peek (read-only, not an attach) at what the kill left behind */
            int fd = open("/dev/shm/varled-vlrc", O_RDONLY);
            if (fd >= 0) { const VLHeader *ph = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
                if (ph != MAP_FAILED) { if (ph->state == VL_STATE_RECLAIM) mid_sweep++; munmap((void *)ph, 4096); } close(fd); }
        }
        VarLed *w; int rc = VarLed_Attach(nm, &w);
        CHECK(rc == VL_OK); if (rc) return 1;
        uint32_t st = atomic_load(&w->hdr->state);
        if (st != VL_STATE_ACTIVE) CHECK(0);
        if (atomic_load(&w->hdr->needs_reclaim) == 0) recovered_flag++;   /* attach already swept */
        killed_in_sweep++;
        total_bad += verify(w, NV + nextra);
        for (int j = 0; j < 5 && nextra < 600; j++, nextra++) {   /* allocate after recovery: must not alias */
            int i = NV + nextra; char name[32]; snprintf(name, sizeof name, "x%d", i);
            len_of[i] = plen(i);
            if (VarLed_Register(w, name, VL_BYTES, &addr[i]) != VL_OK) { CHECK(0); break; }
            gen_of[i] = round; fillbuf(buf, i, len_of[i], round); VarLed_SetBytes(w, addr[i], buf, len_of[i]);
        }
        VarLed_Detach(w);
    }
    /* extra variables were written with differing generations: re-verify only the base set + count them */
    VarLed *f; CHECK(VarLed_Attach(nm, &f) == VL_OK);
    int base_bad = 0; static unsigned char got[1024], want[1024];
    for (int i = 0; i < NV; i++) { uint64_t n; fillbuf(want, i, len_of[i], 0);
        if (VarLed_GetBytes(f, addr[i], got, sizeof got, &n) != VL_OK || n != len_of[i] || memcmp(got, want, n)) base_bad++; }
    printf("   (rounds=120 killed_mid_sweep=%d extra_vars=%d)\n", mid_sweep, nextra);
    CHECK(mid_sweep >= 5);                         /* the test must actually exercise the crash window */
    CHECK(base_bad == 0);
    CHECK(total_bad == 0);
    VarLed_Detach(f); VarLed_Destroy(nm);
    VL_DONE();
}
