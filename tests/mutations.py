#!/usr/bin/env python3
"""Mutation check for the crash harness.

Each mutation breaks the durability protocol in one specific way. For each one
this script copies the sources to a temporary directory, applies the edit,
builds the small-node test binary, runs the crash test and counts how many runs
detect the bug. A harness that misses a mutation entirely is not testing that
part of the protocol.

    python3 tests/mutations.py            # 400 runs, mixed and uniform crash points
    python3 tests/mutations.py 100        # quicker
"""
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent

MUTATIONS = [
    (
        "commit returns before the log is fsynced",
        "src/storage.c",
        "    if (wal_append(k, REC_COMMIT, txid, 0, NULL, 0) < 0) return fail(k);\n"
        "    if (k->wal->ops->sync(k->wal) < 0) return fail(k);\n",
        "    if (wal_append(k, REC_COMMIT, txid, 0, NULL, 0) < 0) return fail(k);\n",
    ),
    (
        "recovery replays the unfinished transaction at the log tail",
        "src/storage.c",
        "    if (k->db->ops->sync(k->db) < 0) goto out;\n"
        "    if (k->wal->ops->truncate(k->wal, 0) < 0) goto out;\n",
        "    for (size_t j = 0; j < np; j++)\n"
        "        if (write_db_page(k, p[j].pgno, p[j].data) < 0) goto out;\n"
        "    if (k->db->ops->sync(k->db) < 0) goto out;\n"
        "    if (k->wal->ops->truncate(k->wal, 0) < 0) goto out;\n",
    ),
    (
        "checkpoint truncates the log before syncing the data file",
        "src/storage.c",
        "    if (k->db->ops->sync(k->db) < 0) return fail(k);\n"
        "    if (k->wal->ops->truncate(k->wal, 0) < 0) return fail(k);\n"
        "    if (k->wal->ops->sync(k->wal) < 0) return fail(k);\n",
        "    if (k->wal->ops->truncate(k->wal, 0) < 0) return fail(k);\n"
        "    if (k->wal->ops->sync(k->wal) < 0) return fail(k);\n"
        "    if (k->db->ops->sync(k->db) < 0) return fail(k);\n",
    ),
]

SRC = ["src/storage.c", "src/btree.c", "src/crc32.c", "src/vfs_posix.c", "src/vfs_sim.c", "tests/test_keel.c"]


def failing_runs(binary, runs, mode):
    out = subprocess.run([binary, str(runs), mode], capture_output=True, text=True)
    seeds = set(re.findall(r"seed (\d+):", out.stderr))
    return len(seeds)


def main():
    runs = int(sys.argv[1]) if len(sys.argv) > 1 else 400
    cc = shutil.which("cc") or "gcc"
    print(f"{'mutation':<62} {'mixed':>10} {'uniform':>10}")
    survived = 0
    for name, path, old, new in MUTATIONS:
        with tempfile.TemporaryDirectory() as tmp:
            tmp = pathlib.Path(tmp)
            for d in ("src", "include", "tests"):
                shutil.copytree(ROOT / d, tmp / d)
            text = (tmp / path).read_text()
            if text.count(old) != 1:
                sys.exit(f"mutation '{name}' no longer applies: update tests/mutations.py")
            (tmp / path).write_text(text.replace(old, new))
            binary = tmp / "t"
            subprocess.run(
                [cc, "-O2", "-std=c11", "-Iinclude", "-Isrc", "-DKEEL_LCAP=4", "-DKEEL_ICAP=4",
                 "-o", str(binary), *SRC],
                cwd=tmp, check=True)
            mixed = failing_runs(str(binary), runs, "mixed")
            uniform = failing_runs(str(binary), runs, "uniform")
            survived += mixed == 0
            print(f"{name:<62} {mixed:>5}/{runs:<4} {uniform:>5}/{runs:<4}")
    sys.exit(1 if survived else 0)


if __name__ == "__main__":
    main()
