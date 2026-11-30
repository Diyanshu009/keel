#ifndef KEEL_INTERNAL_H
#define KEEL_INTERNAL_H

#include "keel.h"

#define PAGE_SIZE 4096
#define META_PGNO 0
#define KEEL_MAGIC 0x4b45454cu /* "KEEL" */
#define KEEL_VERSION 2 /* 2: CRC-32 of bytes 0..4091 stored in the last 4 bytes of every data page */
#define PAGE_CRC_OFF (PAGE_SIZE - 4)

typedef struct meta_page {
    uint32_t magic, version;
    uint32_t root;   /* root page of the B+tree */
    uint32_t npages; /* pages allocated so far (no free list) */
} meta_page;

typedef struct frame {
    uint32_t pgno;
    int pins;
    int dirty;
    int ref;     /* CLOCK reference bit */
    int in_use;
    int hnext;   /* next frame in the same hash bucket */
    int txn_idx; /* index in keel.tpages if modified by the open transaction, else -1 */
    uint8_t *data;
} frame;

typedef struct txn_page {
    int fidx;
    uint32_t pgno;
    int was_dirty;
    uint8_t *before; /* page contents before the transaction touched it; NULL if allocated by it */
} txn_page;

struct keel {
    keel_vfs *vfs;
    keel_file *db, *wal;

    frame *frames;
    int nframes, clock_hand;
    int *buckets;
    int nbuckets;

    uint64_t wal_end, checkpoint_bytes, next_txid;
    uint8_t *walbuf;

    int in_txn, explicit_txn;
    txn_page *tpages;
    int ntpages, ctpages;

    int middle_splits_only;
    int failed; /* sticky: set on any I/O error; the handle must then be abandoned */
    keel_stats stats;
};

/* storage.c: buffer pool, transactions, WAL */
int      pg_get(keel *k, uint32_t pgno);   /* pin page, return frame index or -1 */
void     pg_unpin(keel *k, int fi);
uint8_t *pg_data(keel *k, int fi);
int      pg_write(keel *k, int fi);        /* declare intent to modify (inside a transaction) */
int      pg_alloc(keel *k, uint32_t *pgno);/* new zeroed page, pinned */
int      txn_commit(keel *k);
void     txn_rollback(keel *k);

/* btree.c */
void bt_init_leaf(uint8_t *page);

uint32_t keel_crc32(const void *data, size_t n);

#endif
