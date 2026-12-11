#!/bin/bash
# T1 + T6: Verify the benchmark ran inside the expected TEE on a clean commit.
# Run this AFTER run_benchmark.sh / run_benchmark_snp.sh completes.
# Usage: ./test_sgx_provenance.sh [expected_mode] [output_dir]
#   expected_mode defaults to gramine-sgx (use sev-snp for the AMD SEV-SNP run).
#   output_dir defaults to the plosha_rmfr results root.
set -euo pipefail

FAILURES=0
PASS() { echo "  pass: $1"; }
FAIL() { echo "  FAIL: $1" >&2; FAILURES=$((FAILURES + 1)); }

EXPECTED_MODE="${1:-gramine-sgx}"
OUTPUT_DIR="${2:-$(cd "$(dirname "$0")/../../../../.." && pwd)/schemes/plosha_rmfr}"

echo "========================================"
echo "  T1+T6: TEE Provenance Check ($EXPECTED_MODE)"
echo "  output_dir: $OUTPUT_DIR"
echo "========================================"

# Every PLOSHA experiment directory written by the TEE run. A missing
# directory is a failure, not a skip, so a partial run cannot pass.
# PLOSHA_EXP_DIRS (same name as in run_benchmark.sh) narrows the set for a run
# of selected experiments (run_benchmark_snp.sh --experiment N).
SGX_DIRS="${PLOSHA_EXP_DIRS:-exp1_ablation exp2_scheduling exp3_recovery exp4_granularity exp5_communication exp6_completeness}"

METADATA_FILES=""
for d in $SGX_DIRS; do
    f="$OUTPUT_DIR/$d/run_metadata.txt"
    if [ -f "$f" ]; then
        METADATA_FILES="$METADATA_FILES $f"
    else
        FAIL "missing $f"
    fi
done

if [ -z "$METADATA_FILES" ]; then
    FAIL "No run_metadata.txt found under $OUTPUT_DIR"
    echo "FAIL — $FAILURES failure(s)"
    exit 1
fi

echo ""
echo "[T1] execution_mode must be $EXPECTED_MODE in every metadata file"
for f in $METADATA_FILES; do
    MODE=$(grep "^execution_mode:" "$f" 2>/dev/null | awk '{print $2}' || true)
    if [ "$MODE" = "$EXPECTED_MODE" ]; then
        PASS "execution_mode=$EXPECTED_MODE  ($f)"
    else
        FAIL "execution_mode='$MODE' (expected $EXPECTED_MODE)  in $f"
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
