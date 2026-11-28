/* keel: a small embedded key-value storage engine.
 *
 * On-disk B+tree over 4 KiB pages, a buffer pool with CLOCK eviction,
 * and a write-ahead log of full page images for atomic, durable transactions.
 * Single-threaded. See README.md for design notes and limitations.
 */
#ifndef KEEL_H
#define KEEL_H

#include <stddef.h>
#include <stdint.h>

/* ---- pluggable file system (real POSIX files, or the crash simulator) ---- */
typedef struct keel_file keel_file;
typedef struct keel_file_ops {
    long (*read)(keel_file *f, void *buf, size_t n, uint64_t off); /* bytes read; short at EOF; -1 on error */
    int (*write)(keel_file *f, const void *buf, size_t n, uint64_t off);
    int (*sync)(keel_file *f);
    int (*truncate)(keel_file *f, uint64_t size);
    int64_t (*size)(keel_file *f);
    void (*close)(keel_file *f);
} keel_file_ops;
struct keel_file { const keel_file_ops *ops; };

typedef struct keel_vfs keel_vfs;
struct keel_vfs { keel_file *(*open)(keel_vfs *vfs, const char *name); };

keel_vfs *keel_vfs_posix(void);        /* fsync on every sync */
keel_vfs *keel_vfs_posix_nosync(void); /* sync is a no-op: for isolating fsync cost in benchmarks */

/* ---- database ---- */
typedef struct keel keel;

typedef struct keel_options {
    size_t pool_pages;         /* buffer pool size in pages (default 1024 = 4 MiB) */
    uint64_t checkpoint_bytes; /* checkpoint once the WAL grows past this (default 16 MiB) */
    int middle_splits_only;    /* 1 = always split nodes in half (disables the append-aware split) */
} keel_options;

typedef struct keel_stats {
    uint64_t user_bytes;   /* key + value bytes passed to put */
    uint64_t wal_bytes;    /* bytes appended to the log */
    uint64_t db_bytes;     /* bytes written to the data file */
    uint64_t syncs, commits, checkpoints;
    uint64_t cache_hits, cache_misses;
} keel_stats;

#define KEEL_MAX_VALUE 55

int  keel_open(keel_vfs *vfs, const char *path, const keel_options *opt, keel **out);
int  keel_close(keel *db);    /* checkpoint, then free */
void keel_abandon(keel *db);  /* free without any I/O, as if the process died */

int  keel_begin(keel *db);
int  keel_commit(keel *db);   /* returns only after the commit record is fsynced */
void keel_rollback(keel *db);

/* Outside an explicit transaction, put/del commit on their own. */
int  keel_put(keel *db, uint64_t key, const void *val, size_t len);
int  keel_get(keel *db, uint64_t key, void *val, size_t *len); /* 1 found, 0 absent, -1 error */
int  keel_del(keel *db, uint64_t key);                         /* 1 deleted, 0 absent, -1 error */

typedef int (*keel_scan_fn)(uint64_t key, const void *val, size_t len, void *arg); /* nonzero stops */
long keel_scan(keel *db, uint64_t lo, uint64_t hi, keel_scan_fn fn, void *arg);   /* keys in [lo, hi] */

int  keel_checkpoint(keel *db); /* write back dirty pages, sync, truncate the log */
long keel_check(keel *db);      /* verify tree invariants; returns key count or -1 */
const keel_stats *keel_get_stats(const keel *db);

#endif
