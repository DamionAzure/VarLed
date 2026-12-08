/* VarLed vs the real ADS ABI 4 library: same short key, and long names survive the bridge both ways. */
#include "vl_test.h"
#include "varled.h"
#include "varled_ads_bridge.h"
#include "ads.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ADS_ID 4712
#define ME 10
#define PEER 20

static void test_same_short_key_as_ads(void) {
    static const size_t lens[] = {1, 17, 18, 19, 34, 35, 36, 37, 40, 70, 100, 255, 1000, 4095, 4096};
    char name[4200], a[36], b[36]; int same = 1;
    for (size_t i = 0; i < sizeof lens / sizeof lens[0]; i++) {
        for (int variant = 0; variant < 3; variant++) {
            for (size_t k = 0; k < lens[i]; k++) name[k] = (char)('a' + (k * (variant + 3) + i) % 26);
            name[lens[i]] = 0;
            if (variant == 2 && lens[i] > 1) name[lens[i] - 1] = '_';
            ADS_ShortenKey(name, a); VarLed_ShortenKey(name, b);
            if (strcmp(a, b)) { same = 0; printf("mismatch at len %zu variant %d: %s vs %s\n", lens[i], variant, a, b); }
        }
    }
    CHECK(same);
    strcpy(name, "has spaces and/slashes: and unicode \xc3\xa9 in a long long variable name!!");
    ADS_ShortenKey(name, a); VarLed_ShortenKey(name, b);
    CHECK(!strcmp(a, b));
}

static void test_long_name_through_bridge(void) {
    VarLed *app, *bh; VLBridge *br; uint16_t a, c; ADSMessage m; char buf[36];
    const char *lname = "player.inventory.equipped_weapon.durability_remaining";
    ADS_Destroy(ADS_ID); VarLed_Destroy("vlak1");
    CHECK(ADS_Create(ADS_ID, ADS_MODE_DYNAMIC, 0) == ADS_OK);
    CHECK(VarLed_Create("vlak1", 4 << 20, &app) == VL_OK && VarLed_Attach("vlak1", &bh) == VL_OK);
    CHECK(VLBridge_Start(bh, ADS_ID, ME, PEER, 500, &br) == VL_OK);
    /* VarLed -> ADS: the message key is the ADS short form of the long name */
    CHECK(VarLed_Register(app, lname, VL_I64, &a) == VL_OK && VarLed_SetPublish(app, a, 1) == VL_OK);
    CHECK(VarLed_SetI64(app, a, 87) == VL_OK);
    int got = 0; for (int t = 0; t < 2000 && !got; t += 5) { got = ADS_ReceiveByTo(ADS_ID, PEER, &m) == ADS_OK; if (!got) usleep(5000); }
    CHECK(got);
    if (got) { CHECK(!strcmp(m.key, ADS_ShortenKey(lname, buf)) && strlen(m.key) == 35); ADS_FreeMessage(&m); }
    /* ADS -> VarLed: send under the long name (ADS shortens it); VarLed finds it by the long name */
    int64_t x = 1234, v = 0;
    CHECK(ADS_Send(ADS_ID, ME, PEER, 0, 0, "SET", "varled", "Int64", "another.quite.long.variable.name.for.ingest.test", &x, 8) >= 0);
    int found = 0; for (int t = 0; t < 2000 && !found; t += 5) { found = VarLed_Lookup(app, "another.quite.long.variable.name.for.ingest.test", &c) == VL_OK; if (!found) usleep(5000); }
    CHECK(found);
    for (int t = 0; t < 2000 && v != 1234; t += 5) { VarLed_GetI64(app, c, &v); usleep(5000); }
    CHECK(v == 1234);
    VLBridge_Stop(br); VarLed_Detach(bh); VarLed_Detach(app); VarLed_Destroy("vlak1"); ADS_Destroy(ADS_ID);
}

int main(void) { test_same_short_key_as_ads(); test_long_name_through_bridge(); VL_DONE(); }
