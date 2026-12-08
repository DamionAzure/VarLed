/* Cross-language test helper: vl_helper put|check|destroy <region> */
#include "varled.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 3) return 64;
    const char *cmd = argv[1], *region = argv[2];
    VarLed *v = NULL; uint16_t a;
    if (!strcmp(cmd, "destroy")) return VarLed_Destroy(region) == VL_OK ? 0 : 1;
    if (!strcmp(cmd, "put")) {
        VarLed_Destroy(region);
        if (VarLed_Create(region, 1 << 20, &v) != VL_OK) return 1;
        VarLed_Register(v, "c_i", VL_I64, &a); VarLed_SetI64(v, a, -1234567890123LL);
        VarLed_Register(v, "c_f", VL_F64, &a); VarLed_SetF64(v, a, 3.25);
        VarLed_Register(v, "c_s", VL_STRING, &a); VarLed_SetBytes(v, a, "h\xc3\xa9llo", 6);
        VarLed_Detach(v);
        return 0;
    }
    if (!strcmp(cmd, "check")) {
        if (VarLed_Attach(region, &v) != VL_OK) return 1;
        int64_t i; double f; char buf[64]; uint64_t n;
        if (VarLed_Lookup(v, "py_i", &a) || VarLed_GetI64(v, a, &i) || i != 99) return 2;
        if (VarLed_Lookup(v, "py_f", &a) || VarLed_GetF64(v, a, &f) || f != -0.5) return 3;
        if (VarLed_Lookup(v, "py_s", &a) || VarLed_GetBytes(v, a, buf, sizeof buf, &n) || n != 4 || memcmp(buf, "py\xc3\xbc", 4)) return 4;
        if (VarLed_Lookup(v, "py_b", &a) || VarLed_GetBytes(v, a, buf, sizeof buf, &n) || n != 3 || memcmp(buf, "\x00\xff\x01", 3)) return 5;
        VarLed_Detach(v);
        return 0;
    }
    return 64;
}
