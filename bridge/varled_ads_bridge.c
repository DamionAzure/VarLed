#include "varled_ads_bridge.h"
#include "varled_internal.h"   /* vl_mark_dirty: re-queue a change when ADS is momentarily full */
#include "ads.h"
#include <stdlib.h>
#include <string.h>
#include "varled_os.h"

struct VLBridge {
    VarLed *v; int64_t ads_id; uint8_t me, peer; uint32_t poll_us;
    vl_thread_t th; _Atomic int stop;
};

static const char *tname(int t) {
    switch (t) { case VL_I64: return "Int64"; case VL_F64: return "Float64";
                 case VL_BYTES: return "Bytes"; case VL_STRING: return "String"; }
    return NULL;
}
static int tcode(const char *s) {
    if (!strcmp(s, "Int64")) return VL_I64;
    if (!strcmp(s, "Float64")) return VL_F64;
    if (!strcmp(s, "Bytes")) return VL_BYTES;
    if (!strcmp(s, "String")) return VL_STRING;
    return 0;
}

/* VarLed -> ADS. Returns 1 if a message was sent. */
static int publish_one(VLBridge *b, uint16_t addr) {
    VLInfo info;
    if (VarLed_GetInfo(b->v, addr, &info) != VL_OK) return 0;
    if (info.origin == VarLed_AttachId(b->v)) return 0;          /* our own write: no echo */
    unsigned char word[8], *buf = word; uint64_t len = 8; int rc;
    if (info.type == VL_I64) { int64_t x; rc = VarLed_GetI64(b->v, addr, &x); memcpy(word, &x, 8); }
    else if (info.type == VL_F64) { double d; rc = VarLed_GetF64(b->v, addr, &d); memcpy(word, &d, 8); }
    else {
        buf = NULL; len = 0;
        for (;;) {
            rc = VarLed_GetBytes(b->v, addr, buf, buf ? len : 0, &len);
            if (rc == VL_ERR_BUFSZ) { free(buf); buf = malloc(len ? len : 1); if (!buf) return 0; continue; }
            break;
        }
    }
    int sent = 0;
    if (rc == VL_OK) {
        int32_t r = ADS_Send(b->ads_id, b->peer, b->me, 0, 0, "SET", "varled",
                             tname(info.type), info.name, buf, (uint32_t)len);
        if (r >= 0) sent = 1; else vl_mark_dirty(b->v, addr);     /* ADS full: retry next poll */
    }
    if (buf != word) free(buf);
    return sent;
}

/* ADS -> VarLed. Returns 1 if a message was consumed. */
static int ingest_one(VLBridge *b) {
    ADSMessage m;
    if (ADS_ReceiveByTo(b->ads_id, b->me, &m) != ADS_OK) return 0;
    int t = tcode(m.type);
    if (!strcmp(m.verb, "SET") && t) {
        uint16_t a;
        if (VarLed_Register(b->v, m.key, t, &a) == VL_OK) {       /* type clash or full: message dropped */
            if (t == VL_I64 && m.value_len == 8) { int64_t x; memcpy(&x, m.value, 8); VarLed_SetI64(b->v, a, x); }
            else if (t == VL_F64 && m.value_len == 8) { double d; memcpy(&d, m.value, 8); VarLed_SetF64(b->v, a, d); }
            else if (t == VL_BYTES || t == VL_STRING) VarLed_SetBytes(b->v, a, m.value, m.value_len);
        }
    }
    ADS_FreeMessage(&m);
    return 1;
}

static void *loop(void *arg) {
    VLBridge *b = arg; uint16_t dirty[256];
    while (!atomic_load(&b->stop)) {
        int did = 0;
        size_t n = VarLed_DrainDirty(b->v, dirty, 256);
        for (size_t i = 0; i < n; i++) did |= publish_one(b, dirty[i]);
        for (int k = 0; k < 64 && ingest_one(b); k++) did = 1;
        if (!did) vl_sleep_us(b->poll_us);
    }
    return NULL;
}

int VLBridge_Start(VarLed *v, int64_t ads_id, uint8_t my, uint8_t peer, uint32_t poll_us, VLBridge **out) {
    if (!v || !out) return VL_ERR_ARGS;
    VLBridge *b = calloc(1, sizeof *b);
    if (!b) return VL_ERR_MAP;
    b->v = v; b->ads_id = ads_id; b->me = my; b->peer = peer; b->poll_us = poll_us ? poll_us : 1000;
    if (vl_thread_create(&b->th, loop, b) != 0) { free(b); return VL_ERR_MAP; }
    *out = b;
    return VL_OK;
}

void VLBridge_Stop(VLBridge *b) {
    if (!b) return;
    atomic_store(&b->stop, 1);
    vl_thread_join(b->th);
    free(b);
}
