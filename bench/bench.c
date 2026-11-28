/* Write amplification and throughput vs. transaction batch size and key order.
 *
 *   ./build/bench [N] [--nosync]
 *
 * For each configuration: insert N keys with 32-byte values in transactions of
 * `batch` puts, then checkpoint. Write amplification = every byte the engine
 * wrote (log + data file, including the final checkpoint) / user bytes (key + value).
 */
#define _XOPEN_SOURCE 700
#include "keel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PAGE_RECORD (4096 + 24)
#define COMMIT_RECORD 24

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* bijective 64-bit mix: visiting i = 0..N-1 gives N distinct keys in random order */
static uint64_t mix(uint64_t x) {
    x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; x ^= x >> 33;
    return x;
}

static void cleanup(const char *path) {
    char f[512];
    snprintf(f, sizeof f, "%s.db", path); unlink(f);
    snprintf(f, sizeof f, "%s.wal", path); unlink(f);
}

int main(int argc, char **argv) {
    long n = 100000;
    int nosync = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--nosync") == 0) nosync = 1;
        else n = atol(argv[i]);
    }
    keel_vfs *vfs = nosync ? keel_vfs_posix_nosync() : keel_vfs_posix();
    char dir[] = "/tmp/keel-bench-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    char path[256];
    snprintf(path, sizeof path, "%s/db", dir);

    const int batches[] = { 1, 10, 100, 1000 };
    const char *orders[] = { "sequential", "random" };
    uint8_t val[32];
    memset(val, 0xab, sizeof val);

    printf("keys=%ld (batch 1 with fsync: keys/5), 32-byte values, fsync %s\n\n", n, nosync ? "off" : "on");
    printf("| key order | split | batch | inserts/s | pages logged/commit | log amp | data amp | total write amp | data pages |\n");
    printf("|---|---|---:|---:|---:|---:|---:|---:|---:|\n");
    for (int o = 0; o < 2; o++) {
      for (int pol = 1; pol >= 0; pol--) {
        for (size_t b = 0; b < sizeof batches / sizeof *batches; b++) {
            int batch = batches[b];
            long count = (batch == 1 && !nosync) ? n / 5 : n;
            cleanup(path);
            keel *db;
            keel_options opt = { .pool_pages = 16384, .checkpoint_bytes = 1ull << 40, .middle_splits_only = pol };
            if (keel_open(vfs, path, &opt, &db) < 0) return 1;
            keel_stats s0 = *keel_get_stats(db); /* exclude creating the empty database */

            double t0 = now();
            for (long i = 0; i < count; i++) {
                uint64_t key = o == 0 ? (uint64_t)i : mix((uint64_t)i);
                if (i % batch == 0 && keel_begin(db) < 0) return 1;
                if (keel_put(db, key, val, sizeof val) < 0) return 1;
                if ((i % batch == batch - 1 || i == count - 1) && keel_commit(db) < 0) return 1;
            }
            double secs = now() - t0;
            if (keel_checkpoint(db) < 0) return 1;
            keel_stats s = *keel_get_stats(db);
            if (keel_close(db) < 0) return 1;

            uint64_t user = s.user_bytes - s0.user_bytes;
            uint64_t wal = s.wal_bytes - s0.wal_bytes, data = s.db_bytes - s0.db_bytes;
            uint64_t commits = s.commits - s0.commits;
            double pages_per_commit = (double)(wal - commits * COMMIT_RECORD) / PAGE_RECORD / (double)commits;
            double la = (double)wal / (double)user, da = (double)data / (double)user;
            char f[512];
            snprintf(f, sizeof f, "%s.db", path);
            FILE *fp = fopen(f, "rb");
            long pages = 0;
            if (fp) { fseek(fp, 0, SEEK_END); pages = ftell(fp) / 4096; fclose(fp); }
            printf("| %s | %s | %d | %.0f | %.1f | %.1f | %.1f | %.1f | %ld |\n", orders[o], pol ? "middle" : "append-aware",
                   batch, (double)count / secs, pages_per_commit, la, da, la + da, pages);
            fflush(stdout);
        }
      }
    }
    cleanup(path);
    rmdir(dir);
    return 0;
}
