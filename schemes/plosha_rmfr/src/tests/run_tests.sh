#!/bin/bash
# Run every claim-verification test and write a timestamped evidence log.
# Usage: bash run_tests.sh [--sgx-only | --no-sgx | --snp-only]
#   --no-sgx   skip T1+T6 (need benchmark output) and T7/T8 (need SGX)
#   --sgx-only run only T1+T6 and T8 (after benchmark has finished)
#   --snp-only run only T1+T6 (sev-snp) and T8-SNP (after run_benchmark_snp.sh)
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
echo "dirty     : $(cd "$ROOT_DIR" && git diff --quiet HEAD -- schemes/plosha_rmfr/src/ 2>/dev/null && echo no || echo YES)"
echo "hostname  : $(hostname)"
echo "kernel    : $(uname -r)"
echo "gramine   : $(gramine-sgx --version 2>&1 | head -1 || echo 'not found')"
echo "log_file  : $LOG"
echo "================================================================"

cd "$TESTS_DIR"

# ---------------------------------------------------------
# T2–T5: C++ unit tests (always run, no SGX needed)
# ---------------------------------------------------------
if [ "$MODE" != "--sgx-only" ] && [ "$MODE" != "--snp-only" ]; then
    run_test "T2: Paper equations (Phase II-V) vs hand-computed values"         "make -s all && ./test_equations"

    run_test "T3: Cryptographic layer (Paillier, AES-GCM, HMAC, ECDSA)" \
        "./test_crypto"

    run_test "T4: End-to-end engine and Exp1-6 configuration" \
        "./test_engine"

    if [ "$MODE" != "--no-sgx" ]; then
        # ---------------------------------------------------------
        # T7: Gramine manifest & SGX readiness (needs Gramine, no benchmark)
        # ---------------------------------------------------------
        run_test "T7: Gramine manifest and SGX readiness" \
            "bash test_gramine_manifest.sh"

        # ---------------------------------------------------------
        # T8: Real TEE hardware execution
        # ---------------------------------------------------------
        run_test "T8: Real TEE hardware (report transform inside enclave)" \
            "bash test_tee_hardware.sh"
    fi

    run_test "T10: No references to removed items" \
        "bash test_no_dead_references.sh"

    run_test "T11: Planted faults are detected (no false positives)" \
        "bash test_planted_faults.sh"

    run_test "T12: Same seed and calibration give identical result files on 1 or 3 threads" \
        "bash test_reproducible_outputs.sh"

    run_test "T13: SEV-SNP tooling self-test (manifest, checks, runner)" \
        "bash test_snp_selftest.sh"

    run_test "T14: Paper trace (tex equations, parameters and mismatch witnesses)" \
        "make -s test_paper_trace && ./test_paper_trace"

    run_test "T15: Statistical analysis (plots/stats.py vs tex)" \
        "python3 test_stats.py"

    # T16 reads this log: every matrix row must point at a pass line above.
    sleep 1
    run_test "T16: Paper-to-code traceability matrix (all rows, self-test)" \
        "python3 verify_traceability.py --log '$LOG' --selftest --md '$ROOT_DIR/docs/evidence/TRACEABILITY.md'"
fi

# ---------------------------------------------------------
# T1+T6: SGX provenance (needs benchmark output in exp* dirs)
# ---------------------------------------------------------
if [ "$MODE" != "--no-sgx" ] && [ "$MODE" != "--snp-only" ]; then
    run_test "T1+T6: SGX provenance (execution_mode + clean commit)" \
        "bash test_sgx_provenance.sh gramine-sgx '$ROOT_DIR/schemes/plosha_rmfr'"
fi

# ---------------------------------------------------------
# T1+T6 and T8-SNP: AMD SEV-SNP run (needs run_benchmark_snp.sh output)
# ---------------------------------------------------------
if [ "$MODE" = "--snp-only" ]; then
    run_test "T1+T6: SEV-SNP provenance (execution_mode + clean commit)" \
        "bash test_sgx_provenance.sh sev-snp '$ROOT_DIR/schemes/plosha_rmfr'"
    run_test "T8-SNP: SEV-SNP attestation, key binding, negative self-test" \
        "bash test_tee_hardware_snp.sh '$ROOT_DIR/schemes/plosha_rmfr'"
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
