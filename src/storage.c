/* Buffer pool, transactions, write-ahead log, recovery.
 *
 * Durability protocol (no-steal / no-force, redo-only):
 *  - A page modified by the open transaction stays pinned until commit, so it
 *    can never be evicted (no-steal). Its pre-transaction image is kept in
 *    memory for rollback, so no undo log is needed.
 *  - Commit appends a full image of every modified page, then a commit record,
 *    then fsyncs the log. Data pages are written back later (no-force).
 *  - A dirty page is only ever evicted after its transaction committed, so its
 *    newest image is already durable in the log.
 *  - Checkpoint: write all dirty pages, fsync the data file, then truncate the log.
 *  - Recovery: replay page images of transactions whose commit record is intact.
 *    Every record carries a CRC; replay stops at the first bad one (a torn tail).
 *    Replay is idempotent, so a crash during recovery is harmless.
 */
#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { REC_PAGE = 1, REC_COMMIT = 2 };

typedef struct wal_hdr {
    uint32_t crc; /* over everything after this field, including the payload */
    uint32_t type;
    uint64_t txid;
    uint32_t pgno;
    uint32_t len;
} wal_hdr;
_Static_assert(sizeof(wal_hdr) == 24, "wal header layout");

static int fail(keel *k) { k->failed = 1; return -1; }

/* ---------------- buffer pool ---------------- */

static int hash_find(keel *k, uint32_t pgno) {
    for (int i = k->buckets[pgno % (uint32_t)k->nbuckets]; i >= 0; i = k->frames[i].hnext)
        if (k->frames[i].pgno == pgno) return i;
    return -1;
}

static void hash_insert(keel *k, int fi) {
    uint32_t b = k->frames[fi].pgno % (uint32_t)k->nbuckets;
    k->frames[fi].hnext = k->buckets[b];
    k->buckets[b] = fi;
}

static void hash_remove(keel *k, int fi) {
    int *pp = &k->buckets[k->frames[fi].pgno % (uint32_t)k->nbuckets];
    while (*pp >= 0) {
        if (*pp == fi) { *pp = k->frames[fi].hnext; return; }
        pp = &k->frames[*pp].hnext;
    }
}

/* The last 4 bytes of every page are unused by the tree and meta layouts; they hold a CRC of the
 * rest, so a page damaged after it reached the data file is caught on read instead of trusted. */
static uint32_t page_crc(const uint8_t *data) { return keel_crc32(data, PAGE_CRC_OFF); }

static int page_ok(const uint8_t *data) {
    uint32_t stored;
    memcpy(&stored, data + PAGE_CRC_OFF, 4);
    if (stored == page_crc(data)) return 1;
    for (size_t i = 0; i < PAGE_SIZE; i++) /* an all-zero page was allocated but never written */
        if (data[i]) return 0;
    return 1;
}

static int write_db_page(keel *k, uint32_t pgno, uint8_t *data) {
    uint32_t c = page_crc(data);
    memcpy(data + PAGE_CRC_OFF, &c, 4);
    if (k->db->ops->write(k->db, data, PAGE_SIZE, (uint64_t)pgno * PAGE_SIZE) < 0) return -1;
    k->stats.db_bytes += PAGE_SIZE;
    return 0;
}

/* Return a free frame, evicting an unpinned page with CLOCK if necessary. */
static int grab_frame(keel *k) {
    for (int scanned = 0; scanned < 2 * k->nframes + 1; scanned++) {
        int i = k->clock_hand;
        k->clock_hand = (k->clock_hand + 1) % k->nframes;
        frame *f = &k->frames[i];
        if (!f->in_use) return i;
        if (f->pins > 0) continue;
        if (f->ref) { f->ref = 0; continue; }
        if (f->dirty) {
            /* Unpinned + dirty means committed: its image is already in the durable log. */
            if (write_db_page(k, f->pgno, f->data) < 0) return -1;
            f->dirty = 0;
        }
        hash_remove(k, i);
        f->in_use = 0;
        return i;
    }
    return -1; /* every frame is pinned: pool too small for this transaction */
}

static void frame_setup(keel *k, int i, uint32_t pgno) {
    frame *f = &k->frames[i];
    f->pgno = pgno; f->pins = 1; f->dirty = 0; f->ref = 1; f->in_use = 1; f->txn_idx = -1;
    hash_insert(k, i);
}

int pg_get(keel *k, uint32_t pgno) {
    if (k->failed) return -1;
    int i = hash_find(k, pgno);
    if (i >= 0) {
        k->frames[i].pins++;
        k->frames[i].ref = 1;
        k->stats.cache_hits++;
        return i;
    }
    k->stats.cache_misses++;
    if ((i = grab_frame(k)) < 0) return fail(k);
    long r = k->db->ops->read(k->db, k->frames[i].data, PAGE_SIZE, (uint64_t)pgno * PAGE_SIZE);
    if (r < 0) return fail(k);
    if (r < PAGE_SIZE) memset(k->frames[i].data + r, 0, PAGE_SIZE - (size_t)r);
    else if (!page_ok(k->frames[i].data)) return fail(k); /* corrupted on disk: stop trusting the file */
    frame_setup(k, i, pgno);
    return i;
}

void pg_unpin(keel *k, int fi) { k->frames[fi].pins--; }
uint8_t *pg_data(keel *k, int fi) { return k->frames[fi].data; }

/* ---------------- transactions ---------------- */

static int txn_add(keel *k, int fi, int is_new) {
    if (k->ntpages == k->ctpages) {
        int c = k->ctpages ? k->ctpages * 2 : 64;
        txn_page *n = realloc(k->tpages, (size_t)c * sizeof *n);
        if (!n) return fail(k);
        k->tpages = n;
        k->ctpages = c;
    }
    frame *f = &k->frames[fi];
    txn_page *tp = &k->tpages[k->ntpages];
    tp->fidx = fi;
    tp->pgno = f->pgno;
    tp->was_dirty = f->dirty;
    tp->before = NULL;
    if (!is_new) {
        if (!(tp->before = malloc(PAGE_SIZE))) return fail(k);
        memcpy(tp->before, f->data, PAGE_SIZE);
    }
    f->txn_idx = k->ntpages++;
    f->pins++; /* the transaction's pin: released at commit or rollback */
    f->dirty = 1;
    return 0;
}

int pg_write(keel *k, int fi) {
    if (!k->in_txn) return fail(k);
    if (k->frames[fi].txn_idx >= 0) return 0;
    return txn_add(k, fi, 0);
}

static int pg_new(keel *k, uint32_t pgno) {
    int i = grab_frame(k);
    if (i < 0) return fail(k);
    memset(k->frames[i].data, 0, PAGE_SIZE);
    frame_setup(k, i, pgno);
    if (txn_add(k, i, 1) < 0) return -1;
    return i;
}

int pg_alloc(keel *k, uint32_t *pgno) {
    int m = pg_get(k, META_PGNO);
    if (m < 0) return -1;
    if (pg_write(k, m) < 0) { pg_unpin(k, m); return -1; }
    uint32_t p = ((meta_page *)pg_data(k, m))->npages++;
    pg_unpin(k, m);
    int fi = pg_new(k, p);
    if (fi >= 0) *pgno = p;
    return fi;
}

static void txn_release(keel *k) {
    for (int j = 0; j < k->ntpages; j++) {
        frame *f = &k->frames[k->tpages[j].fidx];
        f->txn_idx = -1;
        f->pins--;
        free(k->tpages[j].before);
    }
    k->ntpages = 0;
    k->in_txn = k->explicit_txn = 0;
}

void txn_rollback(keel *k) {
    for (int j = k->ntpages - 1; j >= 0; j--) {
        txn_page *tp = &k->tpages[j];
        frame *f = &k->frames[tp->fidx];
        f->txn_idx = -1;
        f->pins--;
        if (tp->before) {
            memcpy(f->data, tp->before, PAGE_SIZE);
            f->dirty = tp->was_dirty;
            free(tp->before);
        } else { /* allocated by this transaction: forget it entirely */
            f->dirty = 0;
            if (f->pins == 0) { hash_remove(k, tp->fidx); f->in_use = 0; }
        }
    }
    k->ntpages = 0;
    k->in_txn = k->explicit_txn = 0;
}

/* ---------------- write-ahead log ---------------- */

static int wal_append(keel *k, uint32_t type, uint64_t txid, uint32_t pgno, const uint8_t *data, uint32_t len) {
    wal_hdr h = { 0, type, txid, pgno, len };
    memcpy(k->walbuf, &h, sizeof h);
    if (len) memcpy(k->walbuf + sizeof h, data, len);
    h.crc = keel_crc32(k->walbuf + 4, sizeof h - 4 + len);
    memcpy(k->walbuf, &h.crc, 4);
    if (k->wal->ops->write(k->wal, k->walbuf, sizeof h + len, k->wal_end) < 0) return -1;
    k->wal_end += sizeof h + len;
    k->stats.wal_bytes += sizeof h + len;
    return 0;
}

static int checkpoint(keel *k) {
    for (int i = 0; i < k->nframes; i++) {
        frame *f = &k->frames[i];
        if (f->in_use && f->dirty) {
            if (write_db_page(k, f->pgno, f->data) < 0) return fail(k);
            f->dirty = 0;
        }
    }
    if (k->db->ops->sync(k->db) < 0) return fail(k);
    if (k->wal->ops->truncate(k->wal, 0) < 0) return fail(k);
    if (k->wal->ops->sync(k->wal) < 0) return fail(k);
    k->wal_end = 0;
    k->stats.syncs += 2;
    k->stats.checkpoints++;
    return 0;
}

int txn_commit(keel *k) {
    if (k->failed || !k->in_txn) return -1;
    if (k->ntpages == 0) { k->in_txn = k->explicit_txn = 0; return 0; }
    uint64_t txid = k->next_txid++;
    for (int j = 0; j < k->ntpages; j++)
        if (wal_append(k, REC_PAGE, txid, k->tpages[j].pgno, k->frames[k->tpages[j].fidx].data, PAGE_SIZE) < 0)
            return fail(k);
    if (wal_append(k, REC_COMMIT, txid, 0, NULL, 0) < 0) return fail(k);
    if (k->wal->ops->sync(k->wal) < 0) return fail(k);
    k->stats.syncs++;
    k->stats.commits++;
    txn_release(k); /* pages stay dirty in the pool */
    /* The commit is durable now. A checkpoint failure only poisons the handle. */
    if (k->wal_end >= k->checkpoint_bytes) checkpoint(k);
    return 0;
}

/* ---------------- recovery ---------------- */

typedef struct { uint32_t pgno; uint8_t *data; } pending;

static int recover(keel *k) {
    int64_t wsz = k->wal->ops->size(k->wal);
    if (wsz < 0) return -1;
    if (wsz == 0) return 0;

    pending *p = NULL;
    size_t np = 0, cp = 0;
    uint64_t cur = 0, off = 0;
    int rc = -1;
    wal_hdr h;

    for (;;) {
        long r = k->wal->ops->read(k->wal, k->walbuf, sizeof h, off);
        if (r < 0) goto out;
        if (r < (long)sizeof h) break;
        memcpy(&h, k->walbuf, sizeof h);
        int ok = (h.type == REC_PAGE && h.len == PAGE_SIZE) || (h.type == REC_COMMIT && h.len == 0);
        if (!ok) break;
        if (h.len) {
            r = k->wal->ops->read(k->wal, k->walbuf + sizeof h, h.len, off + sizeof h);
            if (r < 0) goto out;
            if (r < (long)h.len) break;
        }
        if (keel_crc32(k->walbuf + 4, sizeof h - 4 + h.len) != h.crc) break; /* torn tail */

        if (h.type == REC_PAGE) {
            if (h.txid != cur) { /* a new transaction; drop any uncommitted leftovers */
                for (size_t j = 0; j < np; j++) free(p[j].data);
                np = 0;
                cur = h.txid;
            }
            if (np == cp) {
                cp = cp ? cp * 2 : 64;
                pending *n = realloc(p, cp * sizeof *n);
                if (!n) goto out;
                p = n;
            }
            if (!(p[np].data = malloc(PAGE_SIZE))) goto out;
            memcpy(p[np].data, k->walbuf + sizeof h, PAGE_SIZE);
            p[np++].pgno = h.pgno;
        } else {
            if (h.txid == cur)
                for (size_t j = 0; j < np; j++)
                    if (write_db_page(k, p[j].pgno, p[j].data) < 0) goto out;
            for (size_t j = 0; j < np; j++) free(p[j].data);
            np = 0;
            cur = 0;
            if (h.txid >= k->next_txid) k->next_txid = h.txid + 1;
        }
        off += sizeof h + h.len;
    }
    if (k->db->ops->sync(k->db) < 0) goto out;
    if (k->wal->ops->truncate(k->wal, 0) < 0) goto out;
    if (k->wal->ops->sync(k->wal) < 0) goto out;
    rc = 0;
out:
    for (size_t j = 0; j < np; j++) free(p[j].data);
    free(p);
    return rc;
}

/* ---------------- open / close ---------------- */

void keel_abandon(keel *k) {
    if (!k) return;
    for (int j = 0; j < k->ntpages; j++) free(k->tpages[j].before);
    free(k->tpages);
    if (k->frames)
        for (int i = 0; i < k->nframes; i++) free(k->frames[i].data);
    free(k->frames);
    free(k->buckets);
    free(k->walbuf);
    if (k->db) k->db->ops->close(k->db);
    if (k->wal) k->wal->ops->close(k->wal);
    free(k);
}

static int init_new(keel *k) {
    k->in_txn = 1;
    int m = pg_new(k, META_PGNO);
    if (m < 0) return -1;
    meta_page *mp = (meta_page *)pg_data(k, m);
    mp->magic = KEEL_MAGIC;
    mp->version = KEEL_VERSION;
    mp->npages = 1;
    pg_unpin(k, m);

    uint32_t root;
    int r = pg_alloc(k, &root);
    if (r < 0) return -1;
    bt_init_leaf(pg_data(k, r));
    pg_unpin(k, r);

    if ((m = pg_get(k, META_PGNO)) < 0) return -1;
    ((meta_page *)pg_data(k, m))->root = root;
    pg_unpin(k, m);
    return txn_commit(k);
}

int keel_open(keel_vfs *vfs, const char *path, const keel_options *opt, keel **out) {
    keel *k = calloc(1, sizeof *k);
    if (!k) return -1;
    k->vfs = vfs;
    k->nframes = (int)(opt && opt->pool_pages ? opt->pool_pages : 1024);
    if (k->nframes < 16) k->nframes = 16;
    k->checkpoint_bytes = opt && opt->checkpoint_bytes ? opt->checkpoint_bytes : (16u << 20);
    k->next_txid = 1;
    k->middle_splits_only = opt ? opt->middle_splits_only : 0;
    k->nbuckets = 2 * k->nframes;

    k->frames = calloc((size_t)k->nframes, sizeof *k->frames);
    k->buckets = malloc((size_t)k->nbuckets * sizeof *k->buckets);
    k->walbuf = malloc(sizeof(wal_hdr) + PAGE_SIZE);
    if (!k->frames || !k->buckets || !k->walbuf) goto fail;
    for (int i = 0; i < k->nbuckets; i++) k->buckets[i] = -1;
    for (int i = 0; i < k->nframes; i++)
        if (!(k->frames[i].data = malloc(PAGE_SIZE))) goto fail;

    char name[1024];
    snprintf(name, sizeof name, "%s.db", path);
    k->db = vfs->open(vfs, name);
    snprintf(name, sizeof name, "%s.wal", path);
    k->wal = vfs->open(vfs, name);
    if (!k->db || !k->wal) goto fail;

    if (recover(k) < 0) goto fail;
    int64_t sz = k->db->ops->size(k->db);
    if (sz < 0) goto fail;
    if (sz == 0) {
        if (init_new(k) < 0) goto fail;
    } else {
        int m = pg_get(k, META_PGNO);
        if (m < 0) goto fail;
        meta_page *mp = (meta_page *)pg_data(k, m);
        int ok = mp->magic == KEEL_MAGIC && mp->version == KEEL_VERSION;
        pg_unpin(k, m);
        if (!ok) goto fail;
    }
    *out = k;
    return 0;
fail:
    keel_abandon(k);
    return -1;
}

int keel_close(keel *k) {
    if (k->in_txn) txn_rollback(k);
    int rc = k->failed ? -1 : checkpoint(k);
    keel_abandon(k);
    return rc;
}

int keel_checkpoint(keel *k) {
    if (k->failed || k->in_txn) return -1;
    return checkpoint(k);
}

int keel_begin(keel *k) {
    if (k->failed || k->in_txn) return -1;
    k->in_txn = k->explicit_txn = 1;
    return 0;
}

int keel_commit(keel *k) { return k->explicit_txn ? txn_commit(k) : -1; }
void keel_rollback(keel *k) { if (k->in_txn) txn_rollback(k); }
const keel_stats *keel_get_stats(const keel *k) { return &k->stats; }
