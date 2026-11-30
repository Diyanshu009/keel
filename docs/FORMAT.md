# On-disk format

keel keeps two files: `<name>.db` (pages) and `<name>.wal` (log). Everything is written in host byte order with the structs' natural layout, so files are not portable between machines of different endianness. The `_Static_assert`s in `src/btree.c` and `src/storage.c` pin the sizes below.

## Data file

A sequence of 4096-byte pages. Page *n* starts at byte `n * 4096`.

The last 4 bytes of every page (offset 4092) hold a CRC-32 of bytes 0–4091, written each time the page goes to the data file. Both tree layouts end at or before byte 4092, so the field never overlaps data. A page whose CRC doesn't match is treated as corruption: the read fails and the handle stops accepting operations. An all-zero page counts as valid, since it was allocated but never written.

### Page 0: meta

| offset | size | field | notes |
|---:|---:|---|---|
| 0 | 4 | magic | `0x4b45454c` ("KEEL") |
| 4 | 4 | version | 2 (version 1 files had no page checksums and are refused) |
| 8 | 4 | root | page number of the B+tree root |
| 12 | 4 | npages | pages allocated so far. There is no free list, so this only grows |

The rest of the page is unused.

### Node header (first 8 bytes of every tree page)

| offset | size | field | notes |
|---:|---:|---|---|
| 0 | 1 | type | 1 = leaf, 2 = inner |
| 1 | 1 | pad | |
| 2 | 2 | n | entries (leaf) or keys (inner) in use |
| 4 | 4 | next | leaf: page number of the right sibling, 0 at the right edge. Inner: unused |

### Leaf page

Up to 63 entries of 64 bytes each, starting at offset 8 and sorted by key (8 + 63 × 64 = 4040 bytes used).

| offset in entry | size | field |
|---:|---:|---|
| 0 | 8 | key (unsigned 64-bit) |
| 8 | 1 | value length, 0–55 |
| 9 | 55 | value bytes, inline |

Fixed-size entries keep the code short and make binary search trivial. The cost is that a leaf holds at most 63 keys no matter how small the values are, and values over 55 bytes aren't supported.

### Inner page

| offset | size | field |
|---:|---:|---|
| 8 | 340 × 8 | separator keys, sorted |
| 2728 | 341 × 4 | child page numbers |

`child[i]` covers keys in `[key[i-1], key[i])`. With 340 separators, a tree of height 3 addresses about 340² × 63 ≈ 7.3 million keys.

## Log file

An append-only sequence of records, truncated to zero at each checkpoint. Each record is a 24-byte header followed by `len` bytes of payload.

| offset | size | field | notes |
|---:|---:|---|---|
| 0 | 4 | crc | CRC-32 (IEEE, reflected, polynomial `0xEDB88320`) of bytes 4 through the end of the payload |
| 4 | 4 | type | 1 = page image, 2 = commit |
| 8 | 8 | txid | transaction id, increasing |
| 16 | 4 | pgno | page number (page records only) |
| 20 | 4 | len | 4096 for a page image, 0 for a commit |

A transaction is a run of page records with one txid followed by a commit record with the same txid.

## Reading the log back

Recovery reads records from offset 0 and stops at the first one that is short, has an unknown type or length, or fails its CRC. That point is treated as the end of the log, since a crash can leave a partial or torn record there. Page images of a transaction are buffered until its commit record arrives, then written to the data file. Images from a transaction with no commit record are discarded. After the scan, recovery syncs the data file, truncates the log and syncs it.

Replaying a page image twice gives the same page, so a crash during recovery is handled by running recovery again. The crash tests do exactly that in half of their runs.

## What the format doesn't protect

- Page checksums detect corruption; they don't repair it. A damaged page makes the database refuse further work instead of returning wrong data, and there is no second copy to fall back on. A disk that silently loses a whole synced write can still roll a page back to an older valid version, which no per-page checksum can see.
- The meta page is written in place. It is protected the same way as any other page, through its image in the log, but there is no second copy.
