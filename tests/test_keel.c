#define _XOPEN_SOURCE 700
#include "keel.h"
#include "keel_sim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "  %s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); failures++; return; } } while (0)

#if defined(KEEL_LCAP) && KEEL_LCAP < 16
#define SMALL_NODES 1
#else
#define SMALL_NODES 0
#endif

static uint64_t rs = 88172645463325252ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

/* value for (key, version): length and bytes both depend on both */
static size_t make_val(uint64_t key, uint32_t ver, uint8_t *buf) {
    size_t len = 4 + (size_t)((key * 7 + ver) % (KEEL_MAX_VALUE - 3));
    memcpy(buf, &ver, 4);
    for (size_t i = 4; i < len; i++) buf[i] = (uint8_t)(key * 31 + ver * 17 + i);
    return len;
}

static int val_is(keel *db, uint64_t key, uint32_t ver) {
    uint8_t got[KEEL_MAX_VALUE], want[KEEL_MAX_VALUE];
    size_t glen = 0;
    int r = keel_get(db, key, got, &glen);
    if (r < 0) return 0;
    if (ver == 0) return r == 0;
    size_t wlen = make_val(key, ver, want);
    return r == 1 && glen == wlen && memcmp(got, want, wlen) == 0;
}

static void test_basic(void) {
    keel_vfs *vfs = keel_sim_new();
    keel *db;
    CHECK(keel_open(vfs, "t", NULL, &db) == 0);
    enum { N = 5000 };
    static uint64_t keys[N];
    for (int i = 0; i < N; i++) keys[i] = (uint64_t)i * 3;
    for (int i = N - 1; i > 0; i--) { int j = (int)(rnd() % (uint64_t)(i + 1)); uint64_t t = keys[i]; keys[i] = keys[j]; keys[j] = t; }
    uint8_t v[KEEL_MAX_VALUE];
    for (int i = 0; i < N; i++) CHECK(keel_put(db, keys[i], v, make_val(keys[i], 1, v)) == 0);
    for (int i = 0; i < N; i++) CHECK(val_is(db, (uint64_t)i * 3, 1));
    CHECK(keel_get(db, 1, NULL, NULL) == 0);
    for (int i = 0; i < N; i += 2) CHECK(keel_put(db, (uint64_t)i * 3, v, make_val((uint64_t)i * 3, 2, v)) == 0);
    for (int i = 0; i < N; i += 5) CHECK(keel_del(db, (uint64_t)i * 3) == 1);
    CHECK(keel_del(db, 1) == 0);
    for (int i = 0; i < N; i++) CHECK(val_is(db, (uint64_t)i * 3, i % 5 == 0 ? 0 : i % 2 == 0 ? 2 : 1));
    CHECK(keel_check(db) == N - N / 5);
    CHECK(keel_scan(db, 0, UINT64_MAX, NULL, NULL) == N - N / 5);
    CHECK(keel_put(db, 7, v, KEEL_MAX_VALUE + 1) == -1);
    CHECK(keel_close(db) == 0);
    keel_sim_free(vfs);
}

/* random operations against a reference model */
typedef struct { uint64_t prev; long n; int ok; } scan_state;
static int scan_cb(uint64_t key, const void *val, size_t len, void *arg) {
    (void)val; (void)len;
    scan_state *s = arg;
    if (s->n && key <= s->prev) s->ok = 0;
    s->prev = key;
    s->n++;
    return 0;
}

static void test_model(void) {
    enum { K = 4000, OPS = 120000 };
    static uint32_t model[K];
    memset(model, 0, sizeof model);
    keel_vfs *vfs = keel_sim_new();
    keel *db;
    keel_options o = { .pool_pages = 64, .checkpoint_bytes = 1 << 20 };
    CHECK(keel_open(vfs, "m", &o, &db) == 0);
    uint8_t v[KEEL_MAX_VALUE];
    for (uint32_t op = 1; op <= OPS; op++) {
        uint64_t key = rnd() % K;
        int r = (int)(rnd() % 10);
        if (r < 6) { CHECK(keel_put(db, key, v, make_val(key, op, v)) == 0); model[key] = op; }
        else if (r < 8) { CHECK(keel_del(db, key) == (model[key] != 0)); model[key] = 0; }
        else CHECK(val_is(db, key, model[key]));
        if (op % 20000 == 0) {
            long live = 0;
            for (int i = 0; i < K; i++) live += model[i] != 0;
            CHECK(keel_check(db) == live);
            uint64_t lo = rnd() % K, hi = lo + rnd() % 500;
            long want = 0;
            for (uint64_t i = lo; i <= hi && i < K; i++) want += model[i] != 0;
            scan_state s = { 0, 0, 1 };
            CHECK(keel_scan(db, lo, hi, scan_cb, &s) == want && s.ok);
        }
    }
    for (int i = 0; i < K; i++) CHECK(val_is(db, (uint64_t)i, model[i]));
    CHECK(keel_close(db) == 0);
    keel_sim_free(vfs);
}

static void test_rollback(void) {
    enum { K = 3000 };
    static uint32_t model[K];
    memset(model, 0, sizeof model);
    keel_vfs *vfs = keel_sim_new();
    keel *db;
    keel_options o = { .pool_pages = 4096 };
    CHECK(keel_open(vfs, "r", &o, &db) == 0);
    uint8_t v[KEEL_MAX_VALUE];
    for (uint64_t i = 0; i < K; i += 2) { CHECK(keel_put(db, i, v, make_val(i, 1, v)) == 0); model[i] = 1; }
    CHECK(keel_begin(db) == 0);
    for (uint64_t i = 1; i < K; i += 2) CHECK(keel_put(db, i, v, make_val(i, 9, v)) == 0); /* forces splits */
    for (uint64_t i = 0; i < K; i += 6) CHECK(keel_del(db, i) == 1);
    keel_rollback(db);
    for (uint64_t i = 0; i < K; i++) CHECK(val_is(db, i, model[i]));
    CHECK(keel_check(db) == K / 2);
    /* the handle stays usable, and rolled-back pages don't leak into later work */
    for (uint64_t i = 1; i < K; i += 4) { CHECK(keel_put(db, i, v, make_val(i, 3, v)) == 0); model[i] = 3; }
    CHECK(keel_close(db) == 0);
    CHECK(keel_open(vfs, "r", &o, &db) == 0);
    for (uint64_t i = 0; i < K; i++) CHECK(val_is(db, i, model[i]));
    CHECK(keel_close(db) == 0);
    keel_sim_free(vfs);
}

static void test_posix_reopen(void) {
    char dir[] = "/tmp/keel-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char path[256];
    snprintf(path, sizeof path, "%s/db", dir);
    keel *db;
    uint8_t v[KEEL_MAX_VALUE];
    enum { N = 20000 };
    CHECK(keel_open(keel_vfs_posix(), path, NULL, &db) == 0);
    for (uint64_t i = 0; i < N; i++) {
        if (i % 100 == 0) CHECK(keel_begin(db) == 0);
        CHECK(keel_put(db, i * 7919 % 1000003, v, make_val(i * 7919 % 1000003, 1, v)) == 0);
        if (i % 100 == 99) CHECK(keel_commit(db) == 0);
    }
    CHECK(keel_close(db) == 0);
    CHECK(keel_open(keel_vfs_posix(), path, NULL, &db) == 0);
    for (uint64_t i = 0; i < N; i++) CHECK(val_is(db, i * 7919 % 1000003, 1));
    CHECK(keel_check(db) == N);
    CHECK(keel_close(db) == 0);
    char f[300];
    snprintf(f, sizeof f, "%s.db", path); unlink(f);
    snprintf(f, sizeof f, "%s.wal", path); unlink(f);
    rmdir(dir);
}

/* A byte flipped in the data file after a clean close must be reported, never returned as data. */
static void test_corruption(void) {
    char dir[] = "/tmp/keel-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char path[256], dbf[300], walf[300];
    snprintf(path, sizeof path, "%s/db", dir);
    snprintf(dbf, sizeof dbf, "%s.db", path);
    snprintf(walf, sizeof walf, "%s.wal", path);
    uint8_t v[KEEL_MAX_VALUE];
    enum { N = 3000 };
    for (int trial = 0; trial < 50; trial++) {
        keel *db;
        unlink(dbf); unlink(walf);
        CHECK(keel_open(keel_vfs_posix_nosync(), path, NULL, &db) == 0);
        for (uint64_t i = 0; i < N; i++) CHECK(keel_put(db, i * 13, v, make_val(i * 13, 1, v)) == 0);
        CHECK(keel_close(db) == 0);

        FILE *f = fopen(dbf, "r+b");
        CHECK(f != NULL);
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        long off = (long)(rnd() % (uint64_t)size);
        fseek(f, off, SEEK_SET);
        int old = fgetc(f);
        fseek(f, off, SEEK_SET);
        fputc(old ^ (1 << (rnd() % 8)), f); /* flip one bit */
        fclose(f);

        if (keel_open(keel_vfs_posix_nosync(), path, NULL, &db) != 0) continue; /* meta page hit: refused */
        int errors = 0;
        for (uint64_t i = 0; i < N; i++) {
            uint8_t got[KEEL_MAX_VALUE], want[KEEL_MAX_VALUE];
            size_t glen = 0;
            int r = keel_get(db, i * 13, got, &glen);
            if (r < 0) { errors++; break; }        /* detected */
            size_t wlen = make_val(i * 13, 1, want);
            CHECK(r == 1 && glen == wlen && memcmp(got, want, wlen) == 0); /* never wrong data */
        }
        CHECK(errors == 1 || keel_check(db) < 0); /* the damaged page is unreachable by get only if check finds it */
        keel_abandon(db);
    }
    unlink(dbf); unlink(walf);
    rmdir(dir);
}

/* ascending and descending inserts, under both split policies */
static void test_ordered(void) {
    enum { N = 30000 };
    uint8_t v[KEEL_MAX_VALUE];
    for (int policy = 0; policy < 2; policy++) {
        for (int desc = 0; desc < 2; desc++) {
            keel_vfs *vfs = keel_sim_new();
            keel *db;
            keel_options o = { .pool_pages = 4096, .middle_splits_only = policy };
            CHECK(keel_open(vfs, "o", &o, &db) == 0);
            for (uint64_t i = 0; i < N; i++) {
                uint64_t key = desc ? N - 1 - i : i;
                if (i % 50 == 0) CHECK(keel_begin(db) == 0);
                CHECK(keel_put(db, key, v, make_val(key, 1, v)) == 0);
                if (i % 50 == 49) CHECK(keel_commit(db) == 0);
            }
            CHECK(keel_check(db) == N);
            for (uint64_t i = 0; i < N; i += 7) CHECK(val_is(db, i, 1));
            CHECK(keel_scan(db, 100, 199, NULL, NULL) == 100);
            CHECK(keel_close(db) == 0);
            CHECK(keel_open(vfs, "o", &o, &db) == 0);
            CHECK(keel_check(db) == N);
            CHECK(keel_close(db) == 0);
            keel_sim_free(vfs);
        }
    }
}

/* No-steal means a transaction's pages must all fit in the buffer pool.
 * An oversized transaction must fail cleanly and leave committed data intact. */
static void test_txn_larger_than_pool(void) {
    keel_vfs *vfs = keel_sim_new();
    keel *db;
    keel_options o = { .pool_pages = 16 };
    uint8_t v[KEEL_MAX_VALUE];
    CHECK(keel_open(vfs, "big", &o, &db) == 0);
    for (uint64_t i = 0; i < 100; i++) CHECK(keel_put(db, i, v, make_val(i, 1, v)) == 0);
    CHECK(keel_begin(db) == 0);
    int rc = 0;
    for (uint64_t i = 100; i < 100000 && rc == 0; i++) rc = keel_put(db, i * 1000003 % 999983, v, 8);
    CHECK(rc == -1);
    keel_abandon(db);
    CHECK(keel_open(vfs, "big", &o, &db) == 0);
    for (uint64_t i = 0; i < 100; i++) CHECK(val_is(db, i, 1));
    CHECK(keel_check(db) == 100);
    CHECK(keel_close(db) == 0);
    keel_sim_free(vfs);
}

/* ---------------- crash simulation ---------------- */

enum { CK = 2048, CTXN = 250 };
typedef struct { uint32_t v[CK]; } model_t;

/* Run a seeded workload of small transactions. Returns 1 if it crashed.
 * C = state after the last commit that returned success.
 * T = state including the transaction whose commit was cut short, if any. */
static int workload(keel_vfs *vfs, uint64_t seed, model_t *C, model_t *T, int *inflight) {
    keel_options o = { .pool_pages = SMALL_NODES ? 256 : 32, .checkpoint_bytes = 64 * 1024 };
    memset(C, 0, sizeof *C);
    *T = *C;
    *inflight = 0;
    keel *db;
    if (keel_open(vfs, "crash", &o, &db) < 0) return 1;
    rs = seed * 0x9E3779B97F4A7C15ull | 1;
    uint8_t v[KEEL_MAX_VALUE];
    int ascending = seed % 2; /* odd seeds append in key order: exercises the append-aware split */
    uint64_t next_key = 0;
    for (int t = 0; t < CTXN; t++) {
        *T = *C;
        if (keel_begin(db) < 0) goto crashed;
        int b = 1 + (int)(rnd() % 8);
        for (int j = 0; j < b; j++) {
            uint64_t key = ascending ? (rnd() % 4 == 0 ? rnd() % (next_key + 1) : next_key++) : rnd() % 600;
            if (rnd() % 4 == 0) {
                if (keel_del(db, key) < 0) goto crashed;
                T->v[key] = 0;
            } else {
                uint32_t ver = (uint32_t)(t * 16 + j + 1);
                if (keel_put(db, key, v, make_val(key, ver, v)) < 0) goto crashed;
                T->v[key] = ver;
            }
        }
        if (keel_commit(db) < 0) { *inflight = 1; goto crashed; }
        *C = *T;
    }
    return keel_close(db) < 0;
crashed:
    keel_abandon(db);
    return 1;
}

static int matches(keel *db, const model_t *m) {
    for (int i = 0; i < CK; i++)
        if (!val_is(db, (uint64_t)i, m->v[i])) return 0;
    return 1;
}

/* Crash-point choice. Uniform points rarely land inside the few I/Os around a
 * checkpoint, where ordering bugs live (the checkpoint-order mutation was caught
 * in 11 of 400 uniform runs). In "mixed" mode every third run crashes within
 * 3 operations of a log truncation recorded in the dry run. */
static int steer_mode = 1; /* 0 = uniform only, 1 = mixed */

static void test_crash(int runs) {
    int crashed = 0, inflight_runs = 0, inflight_survived = 0, double_crash = 0, steered = 0;
    for (int run = 1; run <= runs; run++) {
        uint64_t seed = (uint64_t)run;
        model_t C, T;
        int inflight;

        /* dry run to count I/O operations for this seed */
        keel_vfs *dry = keel_sim_new();
        workload(dry, seed, &C, &T, &inflight);
        uint64_t total = keel_sim_ops(dry);
        uint64_t trunc[256];
        size_t ntrunc = keel_sim_truncates(dry, trunc, 256);
        if (ntrunc > 256) ntrunc = 256;
        keel_sim_free(dry);

        keel_vfs *vfs = keel_sim_new();
        rs = seed * 7 + 3;
        uint64_t at = 1 + rnd() % total;
        if (steer_mode && run % 3 == 0 && ntrunc > 0) {
            uint64_t t = trunc[rnd() % ntrunc];
            at = t + 3 > 6 ? t - 3 + rnd() % 7 : 1 + rnd() % (t + 3);
            steered++;
        }
        keel_sim_crash_after(vfs, at);
        int did = workload(vfs, seed, &C, &T, &inflight);
        crashed += did;
        keel_sim_crash(vfs, seed);

        if (run % 4 < 2) { /* crash again, partway through recovery */
            keel *db;
            rs = seed * 13 + 5;
            keel_sim_crash_after(vfs, 1 + rnd() % 12);
            keel_options o = { .pool_pages = 256 };
            if (keel_open(vfs, "crash", &o, &db) == 0) keel_abandon(db);
            keel_sim_crash(vfs, seed + 1000003);
            double_crash++;
        }

        keel *db;
        keel_options o = { .pool_pages = 256 };
        if (keel_open(vfs, "crash", &o, &db) != 0) {
            fprintf(stderr, "  seed %d: reopen failed\n", run);
            failures++;
            keel_sim_free(vfs);
            continue;
        }
        int okC = matches(db, &C), okT = inflight && matches(db, &T);
        if (inflight) { inflight_runs++; inflight_survived += okT && !okC; }
        if (!(okC || okT)) {
            fprintf(stderr, "  seed %d: recovered state matches neither the last commit nor the in-flight one\n", run);
            failures++;
        }
        if (keel_check(db) < 0) {
            fprintf(stderr, "  seed %d: tree invariants broken after recovery\n", run);
            failures++;
        }
        keel_close(db);
        keel_sim_free(vfs);
    }
    printf("  crash runs: %d (%d crashed mid-workload, %d also crashed during recovery, %d steered to a checkpoint)\n", runs, crashed, double_crash, steered);
    printf("  cut-off commits: %d, of which %d turned out durable\n", inflight_runs, inflight_survived);
}

int main(int argc, char **argv) {
    int runs = argc > 1 ? atoi(argv[1]) : 400;
    if (argc > 2 && strcmp(argv[2], "uniform") == 0) steer_mode = 0;
    printf("node capacity: %s\n", SMALL_NODES ? "small (deep trees)" : "full");
    printf("basic\n");       test_basic();
    printf("model\n");       test_model();
    printf("rollback\n");    test_rollback();
    printf("posix reopen\n"); test_posix_reopen();
    printf("txn larger than pool\n"); test_txn_larger_than_pool();
    printf("corruption\n");  test_corruption();
    printf("ordered inserts\n"); test_ordered();
    printf("crash\n");       test_crash(runs);
    if (failures) { printf("FAILED: %d\n", failures); return 1; }
    printf("all passed\n");
    return 0;
}
