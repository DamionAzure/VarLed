#include "varled_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "varled_os.h"

static const char *type_name(int t) {
    switch (t) { case VL_I64: return "Int64"; case VL_F64: return "Float64";
                 case VL_BYTES: return "Bytes"; case VL_STRING: return "String"; }
    return "Unknown";
}

/* Names are untrusted (any bytes are accepted by Register): escape them so a name can never end a
 * row, add a column or forge a value. Ordinary names are written unchanged. TXT is space-delimited,
 * so a space inside a name is written as \x20 there. */
static void put_name(FILE *f, const char *name, int md) {
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        unsigned char c = *p;
        if (c == '\\') fputs("\\\\", f);
        else if (c == '\n') fputs("\\n", f);
        else if (c == '\r') fputs("\\r", f);
        else if (c == '\t') fputs("\\t", f);
        else if (c == '|' && md) fputs("\\|", f);
        else if (c < 0x20 || c == 0x7f || (c == ' ' && !md)) fprintf(f, "\\x%02x", c);
        else fputc(c, f);
    }
}

static void put_value(FILE *f, VarLed *v, uint16_t addr, int type, int md) {
    if (type == VL_I64) { int64_t x; if (VarLed_GetI64(v, addr, &x) == VL_OK) fprintf(f, "%lld", (long long)x); else fputs("<torn>", f); return; }
    if (type == VL_F64) { double d; if (VarLed_GetF64(v, addr, &d) == VL_OK) fprintf(f, "%.17g", d); else fputs("<torn>", f); return; }
    uint64_t len = 0; unsigned char *buf = NULL; int rc;
    for (;;) {                                    /* size may change between calls */
        rc = VarLed_GetBytes(v, addr, buf, buf ? len : 0, &len);
        if (rc == VL_ERR_BUFSZ) { free(buf); buf = malloc(len ? len : 1); if (!buf) return; continue; }
        break;
    }
    if (rc != VL_OK) { fputs("<torn>", f); free(buf); return; }
    if (type == VL_BYTES) { for (uint64_t i = 0; i < len; i++) fprintf(f, "%02x", buf[i]); }
    else {
        fputc('"', f);
        for (uint64_t i = 0; i < len; i++) {
            unsigned char c = buf[i];
            if (c == '"' || c == '\\') { fputc('\\', f); fputc(c, f); }
            else if (c == '\n') fputs("\\n", f);
            else if (c == '\r') fputs("\\r", f);
            else if (c == '\t') fputs("\\t", f);
            else if (c == '|' && md) fputs("\\|", f);
            else if (c < 0x20 || c == 0x7f) fprintf(f, "\\x%02x", c);
            else fputc(c, f);
        }
        fputc('"', f);
    }
    free(buf);
}

int VarLed_SnapshotNow(VarLed *v, const char *path, int fmt) {
    if (!v || !path || (fmt != VL_FMT_TXT && fmt != VL_FMT_MD)) return VL_ERR_ARGS;
    char tmp[600]; snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return VL_ERR_MAP;
    int md = fmt == VL_FMT_MD;
    if (md) fputs("| addr | name | type | value |\n|---|---|---|---|\n", f);
    uint32_t used = atomic_load_explicit(&v->hdr->used_count, memory_order_acquire);
    for (uint32_t a = 0; a < used; a++) {
        VLSlot *s = &v->slots[a];
        if (md) { fprintf(f, "| %u | ", a); put_name(f, s->name, 1); fprintf(f, " | %s | ", type_name(s->type)); }
        else    { fprintf(f, "%u ", a);     put_name(f, s->name, 0); fprintf(f, " %s ", type_name(s->type)); }
        put_value(f, v, (uint16_t)a, s->type, md);
        fputs(md ? " |\n" : "\n", f);
    }
    int bad = ferror(f);
    if (fclose(f) != 0 || bad) { vl_unlink_file(tmp); return VL_ERR_MAP; }
    if (vl_rename_replace(tmp, path) != 0) { vl_unlink_file(tmp); return VL_ERR_MAP; }
    return VL_OK;
}

static void *snap_main(void *arg) {
    VarLed *v = arg;
    while (!atomic_load(&v->snap_stop)) {
        VarLed_SnapshotNow(v, v->snap_path, v->snap_fmt);
        for (uint32_t waited = 0; waited < v->snap_interval_ms && !atomic_load(&v->snap_stop); waited += 10) {
            vl_sleep_us(10 * 1000);
        }
    }
    return NULL;
}

int VarLed_SnapshotStart(VarLed *v, const char *path, int fmt, uint32_t interval_ms) {
    if (!v || !path || strlen(path) >= sizeof v->snap_path || !interval_ms ||
        (fmt != VL_FMT_TXT && fmt != VL_FMT_MD)) return VL_ERR_ARGS;
    if (v->snap_running) return VL_ERR_EXISTS;
    uint64_t me = vl_my_token(), none = 0;
    if (!atomic_compare_exchange_strong(&v->hdr->snapshot_owner, &none, me)) {
        uint64_t owner = none;                     /* held: is its process still alive? */
        if (owner == me || vl_token_alive(owner)) return VL_ERR_EXISTS;
        if (!atomic_compare_exchange_strong(&v->hdr->snapshot_owner, &owner, me)) return VL_ERR_EXISTS;
    }
    strcpy(v->snap_path, path); v->snap_fmt = fmt; v->snap_interval_ms = interval_ms;
    atomic_store(&v->snap_stop, 0);
    if (vl_thread_create(&v->snap_thread, snap_main, v) != 0) {
        uint64_t o = me; atomic_compare_exchange_strong(&v->hdr->snapshot_owner, &o, 0);
        return VL_ERR_MAP;
    }
    v->snap_running = 1; v->snap_pid = vl_pid();
    return VL_OK;
}

void VarLed_SnapshotStop(VarLed *v) {
    if (!v || !v->snap_running) return;
    if (v->snap_pid != vl_pid()) { v->snap_running = 0; return; }   /* forked child: the thread exists only in the parent */
    atomic_store(&v->snap_stop, 1);
    vl_thread_join(v->snap_thread);
    v->snap_running = 0;
    uint64_t me = vl_my_token();
    atomic_compare_exchange_strong(&v->hdr->snapshot_owner, &me, 0);
}
