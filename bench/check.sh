#!/usr/bin/env bash
# Re-runs the benchmark and checks the README's deterministic numbers (write amplification and page
# counts; inserts/s depends on the machine and is not checked). Used by CI.
set -euo pipefail
out=$(./build/bench 100000 --nosync)
# Drop the machine-dependent inserts/s column (5th field).
rows=$(echo "$out" | awk -F'|' 'NF>8 {print $2"|"$3"|"$4"|"$6"|"$9"|"$10}' | tr -s ' ')
fail=0
for want in \
  " sequential | middle | 1 | 1.1 | 116.5 | 3145 " \
  " sequential | middle | 1000 | 34.6 | 6.8 | 3145 " \
  " sequential | append-aware | 1000 | 18.9 | 3.6 | 1595 " \
  " random | middle | 1 | 1.1 | 113.0 | 2289 " \
  " random | middle | 1000 | 602.5 | 64.4 | 2289 "; do
  if echo "$rows" | grep -qF -- "$want"; then echo "ok   $want"; else echo "FAIL $want"; fail=1; fi
done
[ $fail = 0 ] || { echo "$out"; exit 1; }
