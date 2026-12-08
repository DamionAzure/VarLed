/* varled_ctl: small command-line helper for leftover regions (works on Windows and POSIX).
 *   varled_ctl sweep <name> [<name>...]   free regions whose idle deadline has passed
 *                                          (first call on an idle region starts its grace clock)
 *   varled_ctl watch <name> [poll_ms]     sweep repeatedly until the region is gone (use as a Windows "reaper")
 *   varled_ctl destroy <name>             remove a region unconditionally */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "varled.h"
#include "varled_os.h"
int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: varled_ctl sweep|watch|destroy <name> ...\n"); return 2; }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "destroy")) { int rc = VarLed_Destroy(argv[2]); printf("destroy %s: %s\n", argv[2], rc == VL_OK ? "removed" : "not found"); return rc == VL_OK ? 0 : 1; }
    if (!strcmp(cmd, "sweep")) {
        for (int i = 2; i < argc; i++) {
            int rc = VarLed_SweepExpired(argv[i]);
            printf("sweep %s: %s\n", argv[i], rc == 1 ? "freed" : rc == 0 ? "kept" : "not found");
        }
        return 0;
    }
    if (!strcmp(cmd, "watch")) {
        unsigned ms = argc > 3 ? (unsigned)atoi(argv[3]) : 500; if (ms < 20) ms = 20;
        for (;;) {
            int rc = VarLed_SweepExpired(argv[2]);
            if (rc == 1) { printf("watch %s: freed\n", argv[2]); return 0; }
            if (rc < 0) { printf("watch %s: gone\n", argv[2]); return 0; }
            vl_sleep_us((uint64_t)ms * 1000);
        }
    }
    fprintf(stderr, "unknown command %s\n", cmd); return 2;
}
