# Changes

## Unreleased
- Crash harness: every third run now crashes within three I/O operations of a log truncation. Detection of the checkpoint-ordering mutation went from 7 to 24 of 400 runs.
- `tests/mutations.py` and `make mutations`: the three protocol mutations are now scripted and run in CI. They replace hand-made mutation numbers that couldn't be reproduced.
- `docs/FORMAT.md`: byte layout of the meta page, tree nodes and log records.
- The code walkthrough that used to be in `NOTES.md` was study material, not project documentation, and was removed from the repository.

## 2026-11-28
- CI re-runs the benchmark and checks the README's deterministic numbers (`bench/check.sh`).
- MIT license; CI with tests, AddressSanitizer/UBSan and Valgrind.

## 2026-11-27
- First version: B+tree, buffer pool, write-ahead log, recovery, crash simulator, write-amplification benchmark.
