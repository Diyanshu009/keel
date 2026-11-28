Environment: 2 vCPU cloud VM, Linux 6.18.44-fc-v880, gcc 13, -O2, ext4/overlay disk with real fsync. Date: 2026-11-28.

keys=50000 (batch 1 with fsync: keys/5), 32-byte values, fsync on

| key order | split | batch | inserts/s | pages logged/commit | log amp | data amp | total write amp | data pages |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| sequential | middle | 1 | 5170 | 1.1 | 113.2 | 3.2 | 116.4 | 314 |
| sequential | middle | 10 | 41987 | 1.9 | 20.0 | 3.2 | 23.3 | 1573 |
| sequential | middle | 100 | 250408 | 6.2 | 6.3 | 3.2 | 9.6 | 1573 |
| sequential | middle | 1000 | 862308 | 34.5 | 3.6 | 3.2 | 6.8 | 1573 |
| sequential | append-aware | 1 | 4949 | 1.0 | 108.5 | 1.6 | 110.1 | 161 |
| sequential | append-aware | 10 | 44196 | 1.5 | 15.3 | 1.6 | 16.9 | 799 |
| sequential | append-aware | 100 | 280681 | 4.6 | 4.7 | 1.6 | 6.4 | 799 |
| sequential | append-aware | 1000 | 1146976 | 18.9 | 2.0 | 1.6 | 3.6 | 799 |
| random | middle | 1 | 4677 | 1.1 | 110.6 | 2.4 | 113.0 | 231 |
| random | middle | 10 | 19292 | 10.4 | 107.1 | 2.4 | 109.5 | 1151 |
| random | middle | 100 | 41705 | 89.1 | 91.8 | 2.4 | 94.2 | 1151 |
| random | middle | 1000 | 90607 | 433.7 | 44.7 | 2.4 | 47.0 | 1151 |
| random | append-aware | 1 | 3406 | 1.1 | 110.6 | 2.4 | 113.0 | 231 |
| random | append-aware | 10 | 17686 | 10.4 | 107.1 | 2.4 | 109.5 | 1151 |
| random | append-aware | 100 | 41592 | 89.1 | 91.8 | 2.4 | 94.2 | 1151 |
| random | append-aware | 1000 | 96430 | 433.7 | 44.7 | 2.4 | 47.0 | 1151 |
