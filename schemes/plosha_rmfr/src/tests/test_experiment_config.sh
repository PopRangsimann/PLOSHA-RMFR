#!/bin/bash
# T9: Verify experiment configuration matches paper specification.
#
# Checks (without running the full benchmark):
#   A. Exp1 ablation produces all 5 variants including fixed_dmc
#   B. Exp1 sensor sweep reaches 10,000 (extended scale)
#   C. Exp2 fog sweep reaches 100 nodes (extended scale)
#   D. run_benchmark.sh uses NUM_SEEDS=30
set -euo pipefail

TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$TESTS_DIR/../../../.." && pwd)"
SRC_DIR="$TESTS_DIR/.."
TMPDIR_LOCAL="$(mktemp -d)"
trap 'rm -rf "$TMPDIR_LOCAL"' EXIT

FAILURES=0
PASS() { echo "  pass: $1"; }
FAIL() { echo "  FAIL: $1" >&2; FAILURES=$((FAILURES + 1)); }

echo "========================================"
echo "  T9: Experiment Configuration Check"
echo "========================================"

# ---------------------------------------------------------
# A. Exp1 ablation: all 5 variants including fixed_dmc
#    Run --experiment 8 with minimal config (500 sensors,
#    1 epoch) to verify CSV rows contain all variant names.
# ---------------------------------------------------------
echo ""
echo "[A] Exp1 ablation: 5 variants present (including fixed_dmc)"

BINARY="$SRC_DIR/plosha_rmfr"
if [ ! -f "$BINARY" ]; then
    cd "$SRC_DIR" && make -s
fi

DATASET="$ROOT_DIR/dataset/plosha_dataset.csv"
OUT="$TMPDIR_LOCAL/ablation_out"
mkdir -p "$OUT"

"$BINARY" --experiment 8 --epochs 1 \
    --dataset "$DATASET" --output "$OUT" > /dev/null 2>&1

CSV="$OUT/exp1_ablation_aggregation/results.csv"
if [ ! -f "$CSV" ]; then
    FAIL "exp1_ablation_aggregation/results.csv not produced"
else
    for variant in flat_epoch fixed_slot adaptive_slot fixed_dmc full_plosha; do
        if grep -q "$variant" "$CSV"; then
            PASS "variant '$variant' present in Exp1 CSV"
        else
            FAIL "variant '$variant' MISSING from Exp1 CSV"
        fi
    done
    COUNT=$(grep -c "^[^,]" "$CSV" || true)
    # 5 variants × 1 sensor value = 5 data rows + 1 header
    if [ "$COUNT" -ge 6 ]; then
        PASS "Exp1 CSV has at least 5 data rows ($((COUNT-1)) found)"
    else
        FAIL "Exp1 CSV has only $((COUNT-1)) data rows, expected 5"
    fi
fi

# ---------------------------------------------------------
# B. Exp1 sensor sweep reaches 10,000
# ---------------------------------------------------------
echo ""
echo "[B] Exp1 sensor sweep reaches 10,000"

if grep -q "10000" "$SRC_DIR/des_engine.cpp"; then
    PASS "des_engine.cpp contains sensor value 10000"
else
    FAIL "des_engine.cpp does NOT contain sensor value 10000"
fi

# Run with 10000 sensors (1 epoch) to confirm binary accepts it
OUT2="$TMPDIR_LOCAL/scale_out"
mkdir -p "$OUT2"
if "$BINARY" --experiment 8 --epochs 1 --sensors 10000 \
    --dataset "$DATASET" --output "$OUT2" > /dev/null 2>&1; then
    PASS "binary accepts --num-sensors 10000 without error"
else
    FAIL "binary crashed or errored with --num-sensors 10000"
fi

# ---------------------------------------------------------
# C. Exp2 fog sweep reaches 100
# ---------------------------------------------------------
echo ""
echo "[C] Exp2 fog sweep reaches 100 fog nodes"

if grep -q "100}" "$SRC_DIR/des_engine.cpp" || \
   grep -qE "fog_sweep.*100|100.*fog_sweep" "$SRC_DIR/des_engine.cpp"; then
    PASS "des_engine.cpp contains fog sweep value 100"
else
    FAIL "des_engine.cpp does NOT contain fog sweep value 100"
fi

if grep -q "95 100" "$ROOT_DIR/run_benchmark.sh"; then
    PASS "run_benchmark.sh fog sweep in FT-Serverless reaches 100"
else
    FAIL "run_benchmark.sh fog sweep does NOT reach 100"
fi

# ---------------------------------------------------------
# D. NUM_SEEDS=30 in run_benchmark.sh
# ---------------------------------------------------------
echo ""
echo "[D] NUM_SEEDS=30 (matches paper: 30 independent runs)"

if grep -q "^NUM_SEEDS=30" "$ROOT_DIR/run_benchmark.sh"; then
    PASS "NUM_SEEDS=30 in run_benchmark.sh"
else
    ACTUAL=$(grep "^NUM_SEEDS=" "$ROOT_DIR/run_benchmark.sh" | head -1 || echo "not found")
    FAIL "NUM_SEEDS is not 30 — found: $ACTUAL"
fi

echo ""
if [ "$FAILURES" -eq 0 ]; then
    echo "ALL PASSED"
    exit 0
else
    echo "FAIL — $FAILURES failure(s)"
    exit 1
fi
