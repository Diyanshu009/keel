# keel

[![ci](https://github.com/Diyanshu009/keel/actions/workflows/ci.yml/badge.svg)](https://github.com/Diyanshu009/keel/actions/workflows/ci.yml)

A small embedded key-value storage engine in C: an on-disk B+tree, a buffer pool, and a write-ahead log with transactions and crash recovery. About 1,200 lines of C including the crash simulator, no dependencies.

Its main feature is how it's tested. A simulated file system cuts power at a random I/O operation, keeps an arbitrary subset of the unsynced writes (torn to 512-byte sectors), and the engine has to recover to a correct state. 400 seeded crash runs per test build, half of which crash a second time *during recovery*.

## Design

```
 keel_put/get/del/scan ─┐
                        ▼
                 B+tree (btree.c)            4 KiB pages, 63 entries/leaf, 340 separators/inner node
                        │ pg_get / pg_write
                        ▼
          buffer pool + transactions         CLOCK eviction, pinned pages, before-images for rollback
               (storage.c)                   
                 │              │
        commit: page images     eviction / checkpoint
                 ▼              ▼
             db.wal          db.db           through a pluggable VFS: POSIX or crash simulator
```

**Durability protocol: no-steal, no-force, redo-only.**
- A page modified by the open transaction stays pinned, so it can't be evicted (no-steal). Rollback restores in-memory before-images, so there is no undo log.
- Commit appends a full image of every modified page, then a commit record, then `fsync`s the log. Data pages are written back lazily (no-force).
- A dirty page can only be evicted after its transaction committed, so its latest image is already durable in the log.
- Checkpoint: write dirty pages → `fsync` data file → truncate log → `fsync` log.
- Recovery replays page images of transactions whose commit record is intact. Every log record has a CRC-32. Replay stops at the first bad record (a torn tail). Replay is idempotent, so crashing during recovery is safe.

**Guarantee tested:** after any crash, the database equals the state after the last commit that returned success. If a commit was cut short, the state either includes or excludes that whole transaction, never part of it.

## Crash testing

`keel_sim` is an in-memory file system. For each file it keeps the contents as of the last sync plus the list of writes since then. At a chosen I/O operation every call starts failing. `keel_sim_crash()` then rebuilds each file, picking per file one of: drop all unsynced writes, keep all, or keep each 512-byte sector with probability ½. That last mode models reordered and torn writes.

Each run: dry-run a seeded workload to count I/O operations, re-run it with a crash at a uniformly random operation, simulate the reboot, optionally crash again within the first 12 operations of recovery, then reopen and compare every key to a reference model. Half the runs insert keys in ascending order to exercise the append-aware split.

**Does the harness catch real bugs?** I broke the protocol on purpose (mutation testing, small-node build, 400 runs each):

| injected bug | failing runs |
|---|---:|
| commit returns before the log is `fsync`ed | 261 / 400 |
| recovery replays the unfinished transaction at the log tail | 91 / 400 |
| checkpoint truncates the log before syncing the data file | 11 / 400 |

The third bug has a narrow window, and uniform crash points rarely hit it. Steering crash points toward checkpoints is the obvious next improvement to the harness.

## Write amplification vs. batch size

Insert keys with 32-byte values in transactions of 1-1000 puts, then checkpoint. Write amplification = bytes written to log + data file ÷ user bytes (40 per key). Full tables: [`results/`](results/).

100k keys, fsync off (amplification doesn't depend on fsync; this isolates CPU throughput):

| keys | split policy | batch | pages logged / commit | total write amp | data pages | inserts/s |
|---|---|---:|---:|---:|---:|---:|
| sequential | middle | 1 | 1.1 | 116.5 | 3145 | 61.6k |
| sequential | middle | 1000 | 34.6 | 6.8 | 3145 | 1.48M |
| sequential | append-aware | 1 | 1.0 | 110.1 | 1595 | 63.1k |
| sequential | append-aware | 1000 | 18.9 | **3.6** | **1595** | 2.26M |
| random | either | 1 | 1.1 | 113.0 | 2289 | 59k |
| random | either | 1000 | 602.5 | 64.4 | 2289 | 108k |

Page counts and write amplification are deterministic and reproduce exactly; CI re-runs the benchmark and checks them (`bench/check.sh`). `inserts/s` comes from a single run on a 2-vCPU cloud VM with fsync off; it varies by machine and is shown only to compare rows with each other.

**Findings**
1. Logging full 4 KiB page images costs ~110× write amplification at one key per transaction, regardless of key order.
2. Batching amortizes that only when the keys in a batch share pages. Sequential keys: 116× → 6.8×. Random keys: 113× → 64×, because a 1000-key batch dirties ~600 distinct leaves and each is logged in full.
3. Splitting nodes in half leaves sequentially-loaded leaves 50% full (3145 pages vs 2289 for random keys). An *append-aware split* keeps the left node full when the insert lands past the last key on the tree's right edge, the case real engines special-case. It halves the data file (3145 → 1595 pages), cuts write amp at batch 1000 from 6.8× to 3.6×, and leaves random workloads unchanged.

With real `fsync` (50k keys), one-key transactions are fsync-bound at ~5k inserts/s, and batch-1000 reaches ~1.1M/s sequential. Those throughput numbers are single runs and noisy (±30% at batch 1). See [`results/bench_fsync.md`](results/bench_fsync.md).

Finding 2 suggests the next experiment: log only the changed byte ranges of a page (delta records) and measure how much of the random-key amplification goes away.

## Limitations
- Single-threaded; no concurrency control.
- 8-byte integer keys; values up to 55 bytes, stored inline.
- Deletes don't rebalance or free pages; there is no free list.
- A transaction's pages must fit in the buffer pool (a consequence of no-steal). Oversized transactions fail cleanly; that is tested.
- Crash simulation models lost/torn/reordered *unsynced* writes. It does not model a lying disk that loses synced data, or bit rot in the data file. Data pages have no checksums.

## Build and run
Needs a C11 compiler (gcc or clang), make and a POSIX system (Linux or macOS). Valgrind is optional, for `make valgrind`.
```sh
make test        # full-size nodes, then 4-entry nodes (deep trees, constant eviction)
make test-asan   # AddressSanitizer + UBSan
make valgrind
make bench       # or: ./build/bench 100000 --nosync
```

## Layout
```
include/keel.h       public API
include/keel_sim.h   crash-simulating file system
src/storage.c        buffer pool, transactions, WAL, checkpoint, recovery
src/btree.c          B+tree, scans, invariant checker
src/vfs_posix.c      real files
src/vfs_sim.c        simulated power loss
tests/test_keel.c    model-based, ordered-insert, rollback, oversized-txn and crash tests
bench/bench.c        write amplification benchmark
```

Built with AI pair-programming (Claude). See `NOTES.md` for a walkthrough of the code.
