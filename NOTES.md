# Walkthrough and interview prep

Read in this order: `include/keel.h` → `src/storage.c` → `src/btree.c` → `src/vfs_sim.c` → `tests/test_keel.c`. Then do the exercises at the end. If you can't explain a line, don't put the project on your resume yet.

## 30-second version
"I wrote a storage engine in C: a B+tree on 4 KB pages, a buffer pool, and a write-ahead log for crash-safe transactions. The interesting part is testing. I built a fake file system that simulates power loss, dropping or tearing any write that wasn't fsynced, and ran hundreds of seeded crash scenarios, including crashes during recovery. I checked the tests by deliberately breaking the commit protocol and confirming they caught it. Then I measured write amplification and found that splitting B-tree nodes in half wastes half the space on sequential inserts. An append-aware split halved the file size."

## Concepts you must be able to explain

**Page / buffer pool.** Disk I/O happens in 4 KB pages. The pool caches pages in memory frames. `pg_get` pins a page (it can't be evicted while pinned); `pg_unpin` releases it. Eviction uses CLOCK: sweep frames, clear a "recently used" bit on the first pass, evict on the second. It approximates LRU without a linked list.

**Why the WAL?** Writing a B+tree split touches several pages. If power dies after writing some of them, the tree is corrupt. So first append the new page images to a log and fsync it. Once the log is durable the transaction is committed. If we crash later, recovery re-applies the log.

**No-steal / no-force** (names from the ARIES literature):
- *steal* = may an uncommitted page be written to the data file? Here: no. Those pages stay pinned. So we never need to undo anything on disk, only redo.
- *force* = must committed pages be written to the data file at commit? Here: no. The log has them, which is why commit costs one sequential log write + one fsync instead of random page writes.
- Cost of no-steal: a transaction must fit in the buffer pool. `test_txn_larger_than_pool` shows that failure is clean.

**Checkpoint order** matters: write dirty pages → fsync data → truncate log → fsync log. Swap the first fsync and the truncate and a crash can lose committed data. The mutation test proved the harness catches this (11/400 runs).

**Torn writes / CRC.** A crash can leave half of a 4 KB log record on disk. Each record has a CRC-32; recovery stops at the first record whose CRC doesn't match.

**Why recovery is idempotent.** It writes full page images. Writing the same image twice gives the same result, so crashing mid-recovery and recovering again is safe. The double-crash runs test exactly this.

**B+tree split math.** Leaf has 63 slots. Inserting a 64th: split into 32 + 32, push the right leaf's first key up as a separator. Inner nodes: the middle key moves *up* and is not kept in either half. Root split: new root with one key and two children; the tree grows from the top, so all leaves stay at the same depth (`keel_check` verifies this).

**Append-aware split.** If the insert goes past the last key of the *rightmost* leaf, keep the old leaf full (63) and put the new key alone in a new leaf. With sequential keys, leaves end ~100% full instead of 50%. With random keys it rarely triggers, which is why random results didn't change. Why "rightmost" only: in the middle of the tree, a full left neighbor would just split again on the next insert near it.

**Write amplification.** Bytes the engine writes ÷ bytes the user gave it. One 40-byte insert logs a 4,120-byte page record + a 24-byte commit record ≈ 104× before the data file is even touched.

## Questions you'll get
- *Why a B+tree and not a hash table?* Range scans (leaves are linked) and ordered iteration. A hash table can't do `scan(lo, hi)`.
- *What's the complexity of get?* O(log_F N) page reads, F ≈ 340 fanout, so 3 levels cover ~7 million keys.
- *How would you add concurrency?* Latch crabbing on the tree (lock child, release parent if the child is safe), a lock manager or MVCC for transactions, and group commit so concurrent committers share one fsync.
- *How would you cut write amplification?* Log deltas instead of full pages (physiological logging, as in ARIES); or switch to an LSM-tree for write-heavy random workloads.
- *What can the crash simulator NOT catch?* Disks that lose already-fsynced data, bit rot in data pages (no page checksums), and concurrency bugs.
- *What was hardest?* Be honest about what *you* found hard while studying it. One real event from development: one injected bug (replaying uncommitted records when a new transaction starts) was never detected. That turned out to be because that code path is unreachable. Uncommitted records can only be at the end of the log. The meaningful version of that bug was caught 91/400 times.

## Exercises (do these yourself, then you can honestly say you worked on it)
1. Add a free list so deleted-and-emptied leaves get reused. Update `keel_check`.
2. Add a CRC to every data page and detect corruption on read.
3. Make the crash harness bias crash points toward checkpoints. Does the "truncate before sync" mutation get caught more often?
4. Implement delta log records for leaf updates and re-run `bench`. How much of the 64× random-key amplification goes away?

## What an experienced engineer will challenge (and honest answers)
- **"Single-threaded."** Yes: no latches, no lock manager, one transaction at a time. Real engines spend most of their complexity there.
- **"Full-page logging is wasteful."** Yes: ~104x write amplification for a one-key commit. ARIES-style physiological logging or group commit are the fixes.
- **"No-steal limits transaction size."** A transaction must fit in the buffer pool; the test shows it fails cleanly, not that it's solved.
- **"Your crash model is optimistic."** It assumes fsync is honest and that fsynced data survives. Real disks and filesystems have lied (see the 2018 PostgreSQL fsync-gate). There are no page checksums, so bit rot in the data file goes undetected.
- **"Uniform crash points miss narrow windows."** The checkpoint-ordering mutation was caught in only 11/400 runs. Steering crash points at checkpoints is the open fix.
- **"Deletes don't shrink the tree."** Empty leaves aren't merged or reused (no free list), so space isn't reclaimed.
- **"Fixed-size entries: 8-byte integer keys, values up to 55 bytes (`KEEL_MAX_VALUE`)."** Variable-length keys and larger values would need slotted pages or overflow pages, which changes the layout and split logic.
- **Throughput numbers are single runs** and vary across machines; write amplification and page counts are deterministic and reproduced exactly on 2026-11-28.

## Honest framing
Say: "I built it with an AI pair programmer, and I can walk through any part of it." After you've done one of the exercises, you can say which part is yours.
