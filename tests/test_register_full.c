/* Failed long-name registrations must not consume the arena or the name table:
 * with every slot taken, thousands of new long names all fail with VL_ERR_FULL and an existing
 * variable can still store a value afterwards. Also: a type clash must not leak a name entry. */
#include "vl_test.h"
#include "varled.h"
#include <stdio.h>
#include <string.h>

int main(void) {
    VarLed_Destroy("vlf1");
    VarLed *v = NULL; uint16_t a, s0; char n[4200];
    CHECK(VarLed_Create("vlf1", 1 << 20, &v) == VL_OK);            /* small arena: leaks show up fast */
    int made = 0;
    for (int i = 0; i < 65536; i++) { snprintf(n, sizeof n, "s%d", i); if (VarLed_Register(v, n, VL_STRING, &a) == VL_OK) made++; }
    CHECK(made == 65536);
    int full = 0, other = 0;
    for (int i = 0; i < 4000; i++) {                               /* 4000 x ~4 KB names: far more than the arena */
        memset(n, 'a' + i % 20, 4000); n[4000] = 0; snprintf(n + 3900, 100, "%d", i);
        int rc = VarLed_Register(v, n, VL_I64, &a);
        if (rc == VL_ERR_FULL) full++; else other++;
    }
    CHECK(full == 4000 && other == 0);
    char big[2000]; memset(big, 'x', sizeof big);
    CHECK(VarLed_Lookup(v, "s0", &s0) == VL_OK);
    CHECK(VarLed_SetBytes(v, s0, big, sizeof big) == VL_OK);        /* arena still has room */

    /* type clash on an existing long name must leave the table as it was */
    VarLed_Detach(v); VarLed_Destroy("vlf1");
    CHECK(VarLed_Create("vlf1", 1 << 20, &v) == VL_OK);
    const char *ln = "a.very.long.variable.name.that.is.definitely.more.than.35.chars";
    CHECK(VarLed_Register(v, ln, VL_I64, &a) == VL_OK);
    for (int i = 0; i < 5000; i++) CHECK(VarLed_Register(v, ln, VL_F64, &a) == VL_ERR_TYPE);
    CHECK(VarLed_Register(v, ln, VL_I64, &a) == VL_OK);
    VarLed_Detach(v); VarLed_Destroy("vlf1");
    VL_DONE();
}
