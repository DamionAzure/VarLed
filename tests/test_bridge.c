#include "vl_test.h"
#include "varled.h"
#include "varled_ads_bridge.h"
#include "ads.h"
#include <string.h>
#include <unistd.h>

#define ADS_ID 4711
#define ME 10
#define PEER 20

static int recv_peer(ADSMessage *m, int ms) {
    for (int t = 0; t < ms; t += 5) { if (ADS_ReceiveByTo(ADS_ID, PEER, m) == ADS_OK) return 1; usleep(5000); }
    return 0;
}
static int wait_lookup(VarLed *v, const char *n, uint16_t *a, int ms) {
    for (int t = 0; t < ms; t += 5) { if (VarLed_Lookup(v, n, a) == VL_OK) return 1; usleep(5000); }
    return 0;
}
static void send_set(const char *type, const char *key, const void *val, uint32_t len) {
    CHECK(ADS_Send(ADS_ID, ME, PEER, 0, 0, "SET", "varled", type, key, val, len) >= 0);
}

typedef struct { VarLed *app, *bridge_h; VLBridge *b; } Rig;
static Rig up(const char *region) {
    Rig r; ADS_Destroy(ADS_ID); VarLed_Destroy(region);
    if (ADS_Create(ADS_ID, ADS_MODE_DYNAMIC, 0) != ADS_OK) exit(2);
    if (VarLed_Create(region, 4 << 20, &r.app) != VL_OK) exit(2);
    if (VarLed_Attach(region, &r.bridge_h) != VL_OK) exit(2);
    if (VLBridge_Start(r.bridge_h, ADS_ID, ME, PEER, 500, &r.b) != VL_OK) exit(2);
    return r;
}
static void down(Rig r, const char *region) {
    VLBridge_Stop(r.b); VarLed_Detach(r.bridge_h); VarLed_Detach(r.app);
    VarLed_Destroy(region); ADS_Destroy(ADS_ID);
}

static void test_publish(void) {
    Rig r = up("vlbr1"); uint16_t a; ADSMessage m;
    VarLed_Register(r.app, "hp", VL_F64, &a); VarLed_SetPublish(r.app, a, 1);
    VarLed_SetF64(r.app, a, 12.5);
    CHECK(recv_peer(&m, 2000));
    CHECK(!strcmp(m.key, "hp") && !strcmp(m.type, "Float64") && !strcmp(m.verb, "SET"));
    CHECK(m.value_len == 8 && m.to == PEER && m.from == ME);
    double d = 0; if (m.value_len == 8) memcpy(&d, m.value, 8);
    CHECK(d == 12.5);
    ADS_FreeMessage(&m);
    down(r, "vlbr1");
}

static void test_ingest_new_variable(void) {
    Rig r = up("vlbr2"); uint16_t a; int64_t x = 777, got = 0;
    send_set("Int64", "new_var", &x, 8);
    CHECK(wait_lookup(r.app, "new_var", &a, 2000));
    for (int t = 0; t < 2000 && got != 777; t += 5) { VarLed_GetI64(r.app, a, &got); usleep(5000); }
    CHECK(got == 777);
    down(r, "vlbr2");
}

static void test_no_echo(void) {
    Rig r = up("vlbr3"); uint16_t a; ADSMessage m; int64_t x = 5, got = 0;
    VarLed_Register(r.app, "e", VL_I64, &a); VarLed_SetPublish(r.app, a, 1);
    send_set("Int64", "e", &x, 8);
    for (int t = 0; t < 2000 && got != 5; t += 5) { VarLed_GetI64(r.app, a, &got); usleep(5000); }
    CHECK(got == 5);
    usleep(300000);
    CHECK(ADS_ReceiveByTo(ADS_ID, PEER, &m) == ADS_ERR_EMPTY);   /* bridge-written value not sent back */
    down(r, "vlbr3");
}

static void test_string_roundtrip(void) {
    Rig r = up("vlbr4"); uint16_t a; ADSMessage m; enum { N = 10240 };
    char out[N], in[N], back[N + 1]; uint64_t len = 0;
    for (int i = 0; i < N; i++) { out[i] = (char)('a' + i % 26); in[i] = (char)('A' + i % 26); }
    VarLed_Register(r.app, "txt", VL_STRING, &a); VarLed_SetPublish(r.app, a, 1);
    VarLed_SetBytes(r.app, a, out, N);
    CHECK(recv_peer(&m, 2000));
    CHECK(!strcmp(m.type, "String") && m.value_len == N && !memcmp(m.value, out, N));
    ADS_FreeMessage(&m);
    send_set("String", "txt", in, N);
    int ok = 0;
    for (int t = 0; t < 2000 && !ok; t += 5) {
        if (VarLed_GetBytes(r.app, a, back, sizeof back, &len) == VL_OK && len == N && !memcmp(back, in, N)) ok = 1;
        usleep(5000);
    }
    CHECK(ok);
    down(r, "vlbr4");
}

int main(void) { test_publish(); test_ingest_new_variable(); test_no_echo(); test_string_roundtrip(); VL_DONE(); }
