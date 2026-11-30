#include "keel_sim.h"

#include <stdlib.h>
#include <string.h>

#define SIM_MAX_FILES 8
#define SECTOR 512

enum { OP_WRITE, OP_TRUNCATE };
typedef struct { int kind; uint64_t off; size_t len; uint8_t *data; } simop;

typedef struct simfs simfs;
typedef struct {
    keel_file base;
    simfs *fs;
    int used;
    char name[128];
    uint8_t *vol;  size_t vlen, vcap; /* what reads see now */
    uint8_t *dur;  size_t dlen;       /* contents as of the last sync */
    simop *ops;    size_t nops, cops; /* writes since the last sync */
} simfile;

struct simfs {
    keel_vfs base;
    simfile files[SIM_MAX_FILES];
    uint64_t opcount, crash_at;
    int crashed;
    uint64_t trunc_at[256]; /* op index of each truncate, for steering crash points */
    size_t ntrunc;
};

static int tick(simfs *fs) {
    if (fs->crashed) return -1;
    fs->opcount++;
    if (fs->crash_at && fs->opcount >= fs->crash_at) { fs->crashed = 1; return -1; }
    return 0;
}

/* Resize a buffer to n bytes, zero-filling any growth. */
static int resize(uint8_t **b, size_t *len, size_t *cap, size_t n) {
    if (n > *cap) {
        size_t c = *cap ? *cap : 4096;
        while (c < n) c *= 2;
        uint8_t *nb = realloc(*b, c);
        if (!nb) return -1;
        *b = nb;
        *cap = c;
    }
    if (n > *len) memset(*b + *len, 0, n - *len);
    *len = n;
    return 0;
}

static int record(simfile *f, int kind, uint64_t off, size_t len, const void *data) {
    if (f->nops == f->cops) {
        size_t c = f->cops ? f->cops * 2 : 64;
        simop *n = realloc(f->ops, c * sizeof *n);
        if (!n) return -1;
        f->ops = n;
        f->cops = c;
    }
    simop *o = &f->ops[f->nops];
    o->kind = kind; o->off = off; o->len = len; o->data = NULL;
    if (data) {
        if (!(o->data = malloc(len))) return -1;
        memcpy(o->data, data, len);
    }
    f->nops++;
    return 0;
}

static void clear_ops(simfile *f) {
    for (size_t i = 0; i < f->nops; i++) free(f->ops[i].data);
    f->nops = 0;
}

static long s_read(keel_file *kf, void *buf, size_t n, uint64_t off) {
    simfile *f = (simfile *)kf;
    if (off >= f->vlen) return 0;
    size_t avail = f->vlen - off;
    if (n > avail) n = avail;
    memcpy(buf, f->vol + off, n);
    return (long)n;
}

static int s_write(keel_file *kf, const void *buf, size_t n, uint64_t off) {
    simfile *f = (simfile *)kf;
    if (tick(f->fs) < 0) return -1;
    if (off + n > f->vlen && resize(&f->vol, &f->vlen, &f->vcap, off + n) < 0) return -1;
    memcpy(f->vol + off, buf, n);
    return record(f, OP_WRITE, off, n, buf);
}

static int s_truncate(keel_file *kf, uint64_t size) {
    simfile *f = (simfile *)kf;
    if (tick(f->fs) < 0) return -1;
    if (f->fs->ntrunc < sizeof f->fs->trunc_at / sizeof f->fs->trunc_at[0])
        f->fs->trunc_at[f->fs->ntrunc++] = f->fs->opcount;
    if (size < f->vlen) f->vlen = size;
    else if (resize(&f->vol, &f->vlen, &f->vcap, size) < 0) return -1;
    return record(f, OP_TRUNCATE, size, 0, NULL);
}

static int s_sync(keel_file *kf) {
    simfile *f = (simfile *)kf;
    if (tick(f->fs) < 0) return -1;
    uint8_t *d = malloc(f->vlen ? f->vlen : 1);
    if (!d) return -1;
    if (f->vlen) memcpy(d, f->vol, f->vlen); /* vol is NULL while the file is empty */
    free(f->dur);
    f->dur = d;
    f->dlen = f->vlen;
    clear_ops(f);
    return 0;
}

static int64_t s_size(keel_file *kf) { return (int64_t)((simfile *)kf)->vlen; }
static void s_close(keel_file *kf) { (void)kf; /* contents persist in the simulated disk */ }

static const keel_file_ops sim_ops = { s_read, s_write, s_sync, s_truncate, s_size, s_close };

static keel_file *s_open(keel_vfs *v, const char *name) {
    simfs *fs = (simfs *)v;
    for (int i = 0; i < SIM_MAX_FILES; i++)
        if (fs->files[i].used && strcmp(fs->files[i].name, name) == 0) return &fs->files[i].base;
    for (int i = 0; i < SIM_MAX_FILES; i++) {
        simfile *f = &fs->files[i];
        if (f->used) continue;
        memset(f, 0, sizeof *f);
        f->used = 1;
        f->fs = fs;
        f->base.ops = &sim_ops;
        strncpy(f->name, name, sizeof f->name - 1);
        return &f->base;
    }
    return NULL;
}

keel_vfs *keel_sim_new(void) {
    simfs *fs = calloc(1, sizeof *fs);
    if (fs) fs->base.open = s_open;
    return fs ? &fs->base : NULL;
}

void keel_sim_free(keel_vfs *v) {
    simfs *fs = (simfs *)v;
    for (int i = 0; i < SIM_MAX_FILES; i++) {
        clear_ops(&fs->files[i]);
        free(fs->files[i].ops);
        free(fs->files[i].vol);
        free(fs->files[i].dur);
    }
    free(fs);
}

void keel_sim_crash_after(keel_vfs *v, uint64_t n) {
    simfs *fs = (simfs *)v;
    fs->crash_at = n ? fs->opcount + n : 0;
}
uint64_t keel_sim_ops(keel_vfs *v) { return ((simfs *)v)->opcount; }

size_t keel_sim_truncates(keel_vfs *v, uint64_t *out, size_t max) {
    simfs *fs = (simfs *)v;
    size_t n = fs->ntrunc < max ? fs->ntrunc : max;
    memcpy(out, fs->trunc_at, n * sizeof *out);
    return fs->ntrunc;
}
int keel_sim_crashed(keel_vfs *v) { return ((simfs *)v)->crashed; }

static uint64_t next(uint64_t *s) {
    *s ^= *s >> 12; *s ^= *s << 25; *s ^= *s >> 27;
    return *s * 2685821657736338717ull;
}

void keel_sim_crash(keel_vfs *v, uint64_t seed) {
    simfs *fs = (simfs *)v;
    uint64_t rng = seed * 0x9E3779B97F4A7C15ull + 1;
    for (int i = 0; i < SIM_MAX_FILES; i++) {
        simfile *f = &fs->files[i];
        if (!f->used) continue;
        /* 0: nothing unsynced survives; 1: everything does; 2: each sector independently */
        int mode = (int)(next(&rng) % 3);
        uint8_t *b = NULL; size_t len = 0, cap = 0;
        resize(&b, &len, &cap, f->dlen);
        if (f->dlen) memcpy(b, f->dur, f->dlen);
        for (size_t j = 0; j < f->nops; j++) {
            simop *o = &f->ops[j];
            if (o->kind == OP_TRUNCATE) {
                if (mode == 1 || (mode == 2 && (next(&rng) & 1))) {
                    if (o->off < len) len = (size_t)o->off;
                    else resize(&b, &len, &cap, (size_t)o->off);
                }
                continue;
            }
            uint64_t p = o->off, end = o->off + o->len;
            while (p < end) {
                uint64_t chunk_end = (p / SECTOR + 1) * SECTOR;
                if (chunk_end > end) chunk_end = end;
                if (mode == 1 || (mode == 2 && (next(&rng) & 1))) {
                    if (chunk_end > len) resize(&b, &len, &cap, (size_t)chunk_end);
                    memcpy(b + p, o->data + (p - o->off), (size_t)(chunk_end - p));
                }
                p = chunk_end;
            }
        }
        clear_ops(f);
        free(f->vol);
        f->vol = b; f->vlen = len; f->vcap = cap;
        free(f->dur);
        f->dur = malloc(len ? len : 1);
        if (len) memcpy(f->dur, b, len);
        f->dlen = len;
    }
    fs->crashed = 0;
    fs->crash_at = 0;
}
