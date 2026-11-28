Environment: 2 vCPU cloud VM, Linux 6.18.44-fc-v880, gcc 13, -O2. Date: 2026-11-28.

keys=100000 (batch 1 with fsync: keys/5), 32-byte values, fsync off

| key order | split | batch | inserts/s | pages logged/commit | log amp | data amp | total write amp | data pages |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| sequential | middle | 1 | 59472 | 1.1 | 113.3 | 3.2 | 116.5 | 3145 |
| sequential | middle | 10 | 332787 | 1.9 | 20.0 | 3.2 | 23.3 | 3145 |
| sequential | middle | 100 | 928670 | 6.2 | 6.3 | 3.2 | 9.6 | 3145 |
| sequential | middle | 1000 | 1464300 | 34.6 | 3.6 | 3.2 | 6.8 | 3145 |
| sequential | append-aware | 1 | 61909 | 1.0 | 108.5 | 1.6 | 110.1 | 1595 |
| sequential | append-aware | 10 | 410849 | 1.5 | 15.3 | 1.6 | 16.9 | 1595 |
| sequential | append-aware | 100 | 1209671 | 4.6 | 4.7 | 1.6 | 6.4 | 1595 |
| sequential | append-aware | 1000 | 2308349 | 18.9 | 2.0 | 1.6 | 3.6 | 1595 |
| random | middle | 1 | 60671 | 1.1 | 110.7 | 2.3 | 113.0 | 2289 |
| random | middle | 10 | 63986 | 10.5 | 108.3 | 2.3 | 110.7 | 2289 |
| random | middle | 100 | 68825 | 95.6 | 98.5 | 2.3 | 100.8 | 2289 |
| random | middle | 1000 | 106508 | 602.5 | 62.1 | 2.3 | 64.4 | 2289 |
| random | append-aware | 1 | 60238 | 1.1 | 110.7 | 2.3 | 113.0 | 2289 |
| random | append-aware | 10 | 64436 | 10.5 | 108.3 | 2.3 | 110.7 | 2289 |
| random | append-aware | 100 | 66834 | 95.6 | 98.5 | 2.3 | 100.8 | 2289 |
| random | append-aware | 1000 | 107125 | 602.5 | 62.1 | 2.3 | 64.4 | 2289 |
