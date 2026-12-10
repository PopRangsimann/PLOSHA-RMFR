#!/bin/bash
# Run every claim-verification test and write a timestamped evidence log.
# Usage: bash run_tests.sh [--sgx-only | --no-sgx]
#   --no-sgx   skip T1+T6 (need benchmark output) and T7/T8 (need SGX)
#   --sgx-only run only T1+T6 and T8 (after benchmark has finished)
#   (default)  run all tests
set -euo pipefail

TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$TESTS_DIR/../../../.." && pwd)"
EVIDENCE_DIR="$ROOT_DIR/schemes/plosha_rmfr/test_evidence"
mkdir -p "$EVIDENCE_DIR"

TIMESTAMP=$(date -u '+%Y-%m-%dT%H%M%SZ')
LOG="$EVIDENCE_DIR/$TIMESTAMP.log"

MODE="${1:-all}"

# Tee everything: stdout+stderr to terminal AND to the log file
exec > >(tee -a "$LOG") 2>&1

TOTAL=0
PASSED=0
FAILED=0

run_test() {
    local name="$1" cmd="$2"
    TOTAL=$((TOTAL + 1))
    echo ""
    echo "================================================================"
    echo "  $name"
    echo "================================================================"
    if eval "$cmd"; then
        echo ">> RESULT: PASS"
        PASSED=$((PASSED + 1))
    else
        echo ">> RESULT: FAIL" >&2
        FAILED=$((FAILED + 1))
    fi
}

# ---------------------------------------------------------
# Header
# ---------------------------------------------------------
echo "================================================================"
echo "  PLOSHA-RMFR Claim Verification — Evidence Log"
echo "================================================================"
echo "timestamp : $TIMESTAMP"
echo "git_commit: $(cd "$ROOT_DIR" && git rev-parse HEAD 2>/dev/null || echo unknown)"
echo "dirty     : $(cd "$ROOT_DIR" && git diff --quiet -- schemes/plosha_rmfr/src/ src/crypto/ 2>/dev/null && echo no || echo YES)"
echo "hostname  : $(hostname)"
echo "kernel    : $(uname -r)"
echo "gramine   : $(gramine-sgx --version 2>&1 | head -1 || echo 'not found')"
echo "log_file  : $LOG"
echo "================================================================"

cd "$TESTS_DIR"

# ---------------------------------------------------------
# T2–T5: C++ unit tests (always run, no SGX needed)
# ---------------------------------------------------------
if [ "$MODE" != "--sgx-only" ]; then
    run_test "T2: AFLTO threshold direction" \
        "make -s all && ./test_aflto_threshold_direction"

    run_test "T3: RMFR mode completeness (gap fix)" \
        "./test_rmfr_mode_completeness"

    run_test "T4: State migration across failure" \
        "./test_state_migration"

    run_test "T5: Paillier recovery plaintext equality" \
        "./test_paillier_recovery"

    # ---------------------------------------------------------
    # T7: Gramine manifest & SGX readiness (needs Gramine, no benchmark)
    # ---------------------------------------------------------
    run_test "T7: Gramine manifest and SGX readiness" \
        "bash test_gramine_manifest.sh"

    # ---------------------------------------------------------
    # T8: Real TEE hardware execution
    # ---------------------------------------------------------
    run_test "T8: Real TEE hardware (teeTransform inside enclave)" \
        "bash test_tee_hardware.sh"

    # ---------------------------------------------------------
    # T9: Experiment configuration matches paper specification
    # ---------------------------------------------------------
    run_test "T9: Experiment configuration (variants, scale, seeds)" \
        "bash test_experiment_config.sh"

    run_test "T10: No references to removed items" \
        "bash test_no_dead_references.sh"
fi

# ---------------------------------------------------------
# T1+T6: SGX provenance (needs benchmark output in exp* dirs)
# ---------------------------------------------------------
if [ "$MODE" != "--no-sgx" ]; then
    run_test "T1+T6: SGX provenance (execution_mode + clean commit)" \
        "bash test_sgx_provenance.sh '$ROOT_DIR/schemes/plosha_rmfr'"
fi

# ---------------------------------------------------------
# Summary
# ---------------------------------------------------------
echo ""
echo "================================================================"
echo "  SUMMARY"
echo "  Passed : $PASSED / $TOTAL"
echo "  Failed : $FAILED / $TOTAL"
echo "  Log    : $LOG"
echo "================================================================"

if [ "$FAILED" -eq 0 ]; then
    echo "  ALL TESTS PASSED"
    exit 0
else
    echo "  $FAILED TEST(S) FAILED"
    exit 1
fi
