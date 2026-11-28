/* B+tree over fixed-size pages.
 *
 * Leaf:  [hdr][entry * n]            entry = 8-byte key, 1-byte length, 55-byte value
 * Inner: [hdr][key * ICAP][child * (ICAP+1)]
 *        child[i] holds keys in [key[i-1], key[i]).
 * Leaves are linked left-to-right for range scans. Deletes do not rebalance.
 *
 * KEEL_LCAP / KEEL_ICAP can be lowered at compile time so tests build
 * deep trees from a few hundred keys.
 */
#include "internal.h"

#include <stdlib.h>
#include <string.h>

#ifndef KEEL_LCAP
#define KEEL_LCAP 63
#endif
#ifndef KEEL_ICAP
#define KEEL_ICAP 340
#endif

enum { LEAF = 1, INNER = 2 };

typedef struct { uint8_t type, pad; uint16_t n; uint32_t next; } nhdr;
typedef struct { uint64_t key; uint8_t vlen; uint8_t val[KEEL_MAX_VALUE]; } lent;

_Static_assert(sizeof(nhdr) == 8, "node header layout");
_Static_assert(sizeof(lent) == 64, "leaf entry layout");
_Static_assert(8 + KEEL_LCAP * sizeof(lent) <= PAGE_SIZE, "leaf fits in a page");
_Static_assert(8 + KEEL_ICAP * 8 + (KEEL_ICAP + 1) * 4 <= PAGE_SIZE, "inner node fits in a page");

#define HDR(d)    ((nhdr *)(d))
#define LENTS(d)  ((lent *)((d) + 8))
#define IKEYS(d)  ((uint64_t *)((d) + 8))
#define ICHILD(d) ((uint32_t *)((d) + 8 + KEEL_ICAP * 8))

void bt_init_leaf(uint8_t *d) {
    memset(d, 0, PAGE_SIZE);
    HDR(d)->type = LEAF;
}

/* first entry with key >= k */
static int leaf_lb(uint8_t *d, uint64_t key) {
    int lo = 0, hi = HDR(d)->n;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (LENTS(d)[m].key < key) lo = m + 1; else hi = m;
    }
    return lo;
}

/* index of the child covering k: number of separators <= k */
static int inner_ub(uint8_t *d, uint64_t key) {
    int lo = 0, hi = HDR(d)->n;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (IKEYS(d)[m] <= key) lo = m + 1; else hi = m;
    }
    return lo;
}

static int read_root(keel *k, uint32_t *root) {
    int m = pg_get(k, META_PGNO);
    if (m < 0) return -1;
    *root = ((meta_page *)pg_data(k, m))->root;
    pg_unpin(k, m);
    return 0;
}

static int find_leaf(keel *k, uint64_t key) {
    uint32_t pg;
    if (read_root(k, &pg) < 0) return -1;
    for (;;) {
        int f = pg_get(k, pg);
        if (f < 0) return -1;
        uint8_t *d = pg_data(k, f);
        if (HDR(d)->type == LEAF) return f;
        if (HDR(d)->type != INNER) { pg_unpin(k, f); return -1; }
        pg = ICHILD(d)[inner_ub(d, key)];
        pg_unpin(k, f);
    }
}

typedef struct { int split; uint64_t key; uint32_t right; } split_t;

static void set_entry(lent *e, uint64_t key, const void *val, uint8_t vlen) {
    memset(e, 0, sizeof *e);
    e->key = key;
    e->vlen = vlen;
    if (vlen) memcpy(e->val, val, vlen);
}

static int insert_rec(keel *k, uint32_t pg, uint64_t key, const void *val, uint8_t vlen, int rightmost, split_t *out) {
    out->split = 0;
    int f = pg_get(k, pg);
    if (f < 0) return -1;
    uint8_t *d = pg_data(k, f);
    nhdr *h = HDR(d);

    if (h->type == LEAF) {
        lent *e = LENTS(d);
        int i = leaf_lb(d, key), n = h->n;
        if (pg_write(k, f) < 0) goto err;
        if (i < n && e[i].key == key) { /* update in place */
            set_entry(&e[i], key, val, vlen);
            pg_unpin(k, f);
            return 0;
        }
        if (n < KEEL_LCAP) {
            memmove(&e[i + 1], &e[i], (size_t)(n - i) * sizeof(lent));
            set_entry(&e[i], key, val, vlen);
            h->n++;
            pg_unpin(k, f);
            return 0;
        }
        /* split: the right half moves to a new leaf */
        lent tmp[KEEL_LCAP + 1];
        memcpy(tmp, e, (size_t)i * sizeof(lent));
        set_entry(&tmp[i], key, val, vlen);
        memcpy(&tmp[i + 1], &e[i], (size_t)(n - i) * sizeof(lent));
        int total = n + 1, left = total / 2;
        /* Appending past the last key of the rightmost leaf: keep this leaf full and
         * start a new one, instead of leaving two half-empty leaves behind. */
        if (i == n && h->next == 0 && !k->middle_splits_only) left = n;

        uint32_t rpg;
        int rf = pg_alloc(k, &rpg);
        if (rf < 0) goto err;
        uint8_t *rd = pg_data(k, rf);
        bt_init_leaf(rd);
        memcpy(e, tmp, (size_t)left * sizeof(lent));
        memset(&e[left], 0, (size_t)(KEEL_LCAP - left) * sizeof(lent));
        h->n = (uint16_t)left;
        memcpy(LENTS(rd), &tmp[left], (size_t)(total - left) * sizeof(lent));
        HDR(rd)->n = (uint16_t)(total - left);
        HDR(rd)->next = h->next;
        h->next = rpg;

        out->split = 1;
        out->key = LENTS(rd)[0].key;
        out->right = rpg;
        pg_unpin(k, rf);
        pg_unpin(k, f);
        return 0;
    }
    if (h->type != INNER) goto err;

    int i = inner_ub(d, key);
    split_t cs;
    if (insert_rec(k, ICHILD(d)[i], key, val, vlen, rightmost && i == h->n, &cs) < 0) goto err;
    if (!cs.split) { pg_unpin(k, f); return 0; }
    if (pg_write(k, f) < 0) goto err;

    uint64_t *K = IKEYS(d);
    uint32_t *C = ICHILD(d);
    int n = h->n;
    if (n < KEEL_ICAP) {
        memmove(&K[i + 1], &K[i], (size_t)(n - i) * 8);
        memmove(&C[i + 2], &C[i + 1], (size_t)(n - i) * 4);
        K[i] = cs.key;
        C[i + 1] = cs.right;
        h->n++;
        pg_unpin(k, f);
        return 0;
    }
    /* split: the middle separator moves up */
    uint64_t tk[KEEL_ICAP + 1];
    uint32_t tc[KEEL_ICAP + 2];
    memcpy(tk, K, (size_t)i * 8);
    tk[i] = cs.key;
    memcpy(&tk[i + 1], &K[i], (size_t)(n - i) * 8);
    memcpy(tc, C, (size_t)(i + 1) * 4);
    tc[i + 1] = cs.right;
    memcpy(&tc[i + 2], &C[i + 1], (size_t)(n - i) * 4);
    int T = n + 1, mid = T / 2;
    /* Same idea one level up: the new separator went to the end, so keep the left node nearly full. */
    if (i == n && rightmost && !k->middle_splits_only) mid = n - 1;
    int rn = T - mid - 1;

    uint32_t rpg;
    int rf = pg_alloc(k, &rpg);
    if (rf < 0) goto err;
    uint8_t *rd = pg_data(k, rf);
    memset(rd, 0, PAGE_SIZE);
    HDR(rd)->type = INNER;
    memset(K, 0, (size_t)KEEL_ICAP * 8);
    memset(C, 0, (size_t)(KEEL_ICAP + 1) * 4);
    memcpy(K, tk, (size_t)mid * 8);
    memcpy(C, tc, (size_t)(mid + 1) * 4);
    h->n = (uint16_t)mid;
    memcpy(IKEYS(rd), &tk[mid + 1], (size_t)rn * 8);
    memcpy(ICHILD(rd), &tc[mid + 1], (size_t)(rn + 1) * 4);
    HDR(rd)->n = (uint16_t)rn;

    out->split = 1;
    out->key = tk[mid];
    out->right = rpg;
    pg_unpin(k, rf);
    pg_unpin(k, f);
    return 0;
err:
    pg_unpin(k, f);
    return -1;
}

static int bt_put(keel *k, uint64_t key, const void *val, size_t len) {
    uint32_t root;
    if (read_root(k, &root) < 0) return -1;
    split_t s;
    if (insert_rec(k, root, key, val, (uint8_t)len, 1, &s) < 0) return -1;
    if (!s.split) return 0;

    uint32_t np;
    int nf = pg_alloc(k, &np);
    if (nf < 0) return -1;
    uint8_t *d = pg_data(k, nf);
    memset(d, 0, PAGE_SIZE);
    HDR(d)->type = INNER;
    HDR(d)->n = 1;
    IKEYS(d)[0] = s.key;
    ICHILD(d)[0] = root;
    ICHILD(d)[1] = s.right;
    pg_unpin(k, nf);

    int m = pg_get(k, META_PGNO);
    if (m < 0) return -1;
    if (pg_write(k, m) < 0) { pg_unpin(k, m); return -1; }
    ((meta_page *)pg_data(k, m))->root = np;
    pg_unpin(k, m);
    return 0;
}

static int bt_del(keel *k, uint64_t key) {
    int f = find_leaf(k, key);
    if (f < 0) return -1;
    uint8_t *d = pg_data(k, f);
    lent *e = LENTS(d);
    int i = leaf_lb(d, key), n = HDR(d)->n;
    if (i >= n || e[i].key != key) { pg_unpin(k, f); return 0; }
    if (pg_write(k, f) < 0) { pg_unpin(k, f); return -1; }
    memmove(&e[i], &e[i + 1], (size_t)(n - i - 1) * sizeof(lent));
    memset(&e[n - 1], 0, sizeof(lent));
    HDR(d)->n--;
    pg_unpin(k, f);
    return 1;
}

/* Run op inside the caller's transaction, or in its own if there is none. */
static int autocommit(keel *k, int rc_op, int was_auto) {
    if (!was_auto) return rc_op;
    if (rc_op < 0) { txn_rollback(k); return -1; }
    return txn_commit(k) < 0 ? -1 : rc_op;
}

int keel_put(keel *k, uint64_t key, const void *val, size_t len) {
    if (k->failed || len > KEEL_MAX_VALUE || (len && !val)) return -1;
    int was_auto = !k->in_txn;
    if (was_auto) k->in_txn = 1;
    int rc = bt_put(k, key, val, len);
    if (rc == 0) k->stats.user_bytes += 8 + len;
    return autocommit(k, rc, was_auto);
}

int keel_del(keel *k, uint64_t key) {
    if (k->failed) return -1;
    int was_auto = !k->in_txn;
    if (was_auto) k->in_txn = 1;
    return autocommit(k, bt_del(k, key), was_auto);
}

int keel_get(keel *k, uint64_t key, void *val, size_t *len) {
    if (k->failed) return -1;
    int f = find_leaf(k, key);
    if (f < 0) return -1;
    uint8_t *d = pg_data(k, f);
    lent *e = LENTS(d);
    int i = leaf_lb(d, key), found = 0;
    if (i < HDR(d)->n && e[i].key == key) {
        found = 1;
        if (val) memcpy(val, e[i].val, e[i].vlen);
        if (len) *len = e[i].vlen;
    }
    pg_unpin(k, f);
    return found;
}

long keel_scan(keel *k, uint64_t lo, uint64_t hi, keel_scan_fn fn, void *arg) {
    if (k->failed) return -1;
    int f = find_leaf(k, lo);
    if (f < 0) return -1;
    long count = 0;
    for (;;) {
        uint8_t *d = pg_data(k, f);
        lent *e = LENTS(d);
        for (int i = leaf_lb(d, lo); i < HDR(d)->n; i++) {
            if (e[i].key > hi) { pg_unpin(k, f); return count; }
            count++;
            if (fn && fn(e[i].key, e[i].val, e[i].vlen, arg)) { pg_unpin(k, f); return count; }
        }
        uint32_t next = HDR(d)->next; /* 0 = end: page 0 is the meta page, never a leaf */
        pg_unpin(k, f);
        if (!next) return count;
        if ((f = pg_get(k, next)) < 0) return -1;
    }
}

/* ---------------- invariant checker ---------------- */

typedef struct { uint32_t *leaves; size_t n, cap; int leaf_depth; long keys; } chk;

static int chk_node(keel *k, uint32_t pg, int depth, int has_lo, uint64_t lo, int has_hi, uint64_t hi, chk *c) {
    if (depth > 64) return -1;
    int f = pg_get(k, pg);
    if (f < 0) return -1;
    uint8_t *d = pg_data(k, f);
    nhdr *h = HDR(d);
    int bad = 0;

    if (h->type == LEAF) {
        lent *e = LENTS(d);
        if (h->n > KEEL_LCAP) bad = 1;
        for (int i = 0; !bad && i < h->n; i++) {
            if (i && e[i - 1].key >= e[i].key) bad = 1;
            if (has_lo && e[i].key < lo) bad = 1;
            if (has_hi && e[i].key >= hi) bad = 1;
            if (e[i].vlen > KEEL_MAX_VALUE) bad = 1;
        }
        if (c->leaf_depth < 0) c->leaf_depth = depth;
        else if (c->leaf_depth != depth) bad = 1;
        if (!bad) {
            if (c->n == c->cap) {
                c->cap = c->cap ? c->cap * 2 : 256;
                uint32_t *nl = realloc(c->leaves, c->cap * sizeof *nl);
                if (!nl) bad = 1; else c->leaves = nl;
            }
            if (!bad) { c->leaves[c->n++] = pg; c->keys += h->n; }
        }
    } else if (h->type == INNER) {
        uint64_t *K = IKEYS(d);
        int n = h->n;
        if (n < 1 || n > KEEL_ICAP) bad = 1;
        for (int i = 0; !bad && i < n; i++) {
            if (i && K[i - 1] >= K[i]) bad = 1;
            if (has_lo && K[i] < lo) bad = 1;
            if (has_hi && K[i] >= hi) bad = 1;
        }
        for (int i = 0; !bad && i <= n; i++) {
            int clo = i > 0 || has_lo, chi = i < n || has_hi;
            uint64_t l = i > 0 ? K[i - 1] : lo, r = i < n ? K[i] : hi;
            if (chk_node(k, ICHILD(d)[i], depth + 1, clo, l, chi, r, c) < 0) bad = 1;
        }
    } else {
        bad = 1;
    }
    pg_unpin(k, f);
    return bad ? -1 : 0;
}

long keel_check(keel *k) {
    uint32_t root;
    if (k->failed || read_root(k, &root) < 0) return -1;
    chk c = { NULL, 0, 0, -1, 0 };
    long result = -1;
    if (chk_node(k, root, 0, 0, 0, 0, 0, &c) < 0 || c.n == 0) goto out;
    /* the sibling chain must visit exactly the leaves found by the tree walk, in order */
    uint32_t pg = c.leaves[0];
    for (size_t j = 0; j < c.n; j++) {
        if (pg != c.leaves[j]) goto out;
        int f = pg_get(k, pg);
        if (f < 0) goto out;
        pg = HDR(pg_data(k, f))->next;
        pg_unpin(k, f);
    }
    if (pg == 0) result = c.keys;
out:
    free(c.leaves);
    return result;
}
