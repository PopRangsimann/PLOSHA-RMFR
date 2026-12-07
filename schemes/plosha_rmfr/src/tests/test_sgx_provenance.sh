#!/bin/bash
# T1 + T6: Verify the benchmark ran inside a real SGX enclave on a clean commit.
# Run this AFTER run_benchmark.sh completes.
# Usage: ./test_sgx_provenance.sh <output_dir>
#   output_dir defaults to the plosha_rmfr results root.
set -euo pipefail

FAILURES=0
PASS() { echo "  pass: $1"; }
FAIL() { echo "  FAIL: $1" >&2; FAILURES=$((FAILURES + 1)); }

OUTPUT_DIR="${1:-$(cd "$(dirname "$0")/../../../../.." && pwd)/schemes/plosha_rmfr}"

echo "========================================"
echo "  T1+T6: SGX Provenance Check"
echo "  output_dir: $OUTPUT_DIR"
echo "========================================"

# Directories written by the SGX run (--experiment all --skip-native-exp8).
# exp1_ablation_aggregation excluded: --skip-native-exp8 intentionally skips it
#   in the SGX run, so it retains native metadata by design.
# exp7_heterogeneity excluded: legacy experiment not in the current benchmark.
SGX_DIRS="exp2_scheduling_efficiency exp3_failure_rate exp3_workload_intensity \
          exp4_loss_exposure exp5_recovery_comm exp6_aflto_ablation"

METADATA_FILES=""
for d in $SGX_DIRS; do
    f="$OUTPUT_DIR/$d/run_metadata.txt"
    [ -f "$f" ] && METADATA_FILES="$METADATA_FILES $f"
done

if [ -z "$METADATA_FILES" ]; then
    FAIL "No run_metadata.txt found under $OUTPUT_DIR"
    echo "FAIL — $FAILURES failure(s)"
    exit 1
fi

echo ""
echo "[T1] execution_mode must be gramine-sgx in every metadata file"
for f in $METADATA_FILES; do
    MODE=$(grep "^execution_mode:" "$f" 2>/dev/null | awk '{print $2}' || true)
    if [ "$MODE" = "gramine-sgx" ]; then
        PASS "execution_mode=gramine-sgx  ($f)"
    else
        FAIL "execution_mode='$MODE' (expected gramine-sgx)  in $f"
    fi
done

echo ""
echo "[T6] git_commit must not contain '-dirty'"
for f in $METADATA_FILES; do
    COMMIT=$(grep "^git_commit:" "$f" 2>/dev/null | awk '{print $2}' || true)
    if [ -z "$COMMIT" ]; then
        FAIL "git_commit field missing  in $f"
    elif echo "$COMMIT" | grep -q -- "-dirty"; then
        FAIL "git_commit='$COMMIT' contains -dirty (uncommitted changes at run time)  in $f"
    else
        PASS "git_commit=$COMMIT  ($f)"
    fi
done

echo ""
if [ "$FAILURES" -eq 0 ]; then
    echo "ALL PASSED"
    exit 0
else
    echo "FAIL — $FAILURES failure(s)"
    exit 1
fi
