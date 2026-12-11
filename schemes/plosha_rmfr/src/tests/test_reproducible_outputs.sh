#!/bin/bash
# T12: end-to-end reproducibility. The same experiment with the same
# calibration file must write identical result files whether it runs on one
# thread or several (only measured-CPU columns may differ). A calibration is
# measured once and shared, as run_benchmark.sh does.
set -euo pipefail
TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC_DIR="$(cd "$TESTS_DIR/.." && pwd)"
DATASET="$(cd "$SRC_DIR/../../.." && pwd)/dataset/plosha_dataset.csv"
WORK="$(mktemp -d)"
trap 'rm -rf -- "$WORK"' EXIT
(cd "$SRC_DIR" && make -s)
"$SRC_DIR/plosha_rmfr" --calibrate "$WORK/cal.txt" --threads 3 >/dev/null
for t in 1 3; do
    mkdir -p "$WORK/t$t"
    "$SRC_DIR/plosha_rmfr" --experiment 3 --smoke --runs 3 --epochs 4 --threads "$t" \
        --dataset "$DATASET" --calibration "$WORK/cal.txt" --output "$WORK/t$t" >/dev/null
done
python3 - "$WORK/t1" "$WORK/t3" <<'PY'
import csv, glob, os, sys
a, b = sys.argv[1], sys.argv[2]
files = sorted(glob.glob(a + "/*/*.csv"))
if not files:
    sys.exit("no result files written")
bad = 0
for f in files:
    g = b + f[len(a):]
    if not os.path.isfile(g):
        print("missing", g); bad += 1; continue
    A, B = list(csv.reader(open(f))), list(csv.reader(open(g)))
    if len(A) != len(B) or A[0] != B[0]:
        print("shape differs", os.path.basename(f)); bad += 1; continue
    skip = {i for i, h in enumerate(A[0]) if "measured" in h or "selection_latency" in h}
    for ra, rb in zip(A[1:], B[1:]):
        for i, (x, y) in enumerate(zip(ra, rb)):
            if i not in skip and x != y:
                bad += 1
                if bad <= 5: print(os.path.basename(f), A[0][i], x, y)
print(f"{len(files)} files compared, {bad} differences")
sys.exit(1 if bad else 0)
PY
