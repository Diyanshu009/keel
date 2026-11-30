# Changes

## Unreleased
- Data pages carry a CRC-32 in their last 4 bytes, checked on every read from the data file (format version 2). In a one-off ASan harness that flips 1–8 random bytes in a closed database, `keel_check` used to pass in 286 of 300 runs, so the damage was invisible; now all 300 are reported. `test_corruption` flips one bit per trial and checks that a read either returns the right value or fails.
- `make test-asan` treats every sanitizer report as fatal; this surfaced a NULL `memcpy` in the crash simulator, now fixed.
- Crash harness: every third run now crashes within three I/O operations of a log truncation. Detection of the checkpoint-ordering mutation went from 7 to 24 of 400 runs.
- `tests/mutations.py` and `make mutations`: the three protocol mutations are now scripted and run in CI. They replace hand-made mutation numbers that couldn't be reproduced.
- `docs/FORMAT.md`: byte layout of the meta page, tree nodes and log records.
- The code walkthrough that used to be in `NOTES.md` was study material, not project documentation, and was removed from the repository.

## 2026-11-28
- CI re-runs the benchmark and checks the README's deterministic numbers (`bench/check.sh`).
- MIT license; CI with tests, AddressSanitizer/UBSan and Valgrind.

## 2026-11-27
- First version: B+tree, buffer pool, write-ahead log, recovery, crash simulator, write-amplification benchmark.
