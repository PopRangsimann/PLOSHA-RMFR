#!/bin/bash
# T10: Removed code, files and metrics must not come back or be referenced.
# Fails on any hit, so a stale reference cannot slip through.
set -uo pipefail

TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$TESTS_DIR/../../../.." && pwd)"
cd "$ROOT_DIR"

FAILURES=0
PASS() { echo "  pass: $1"; }
FAIL() { echo "  FAIL: $1" >&2; FAILURES=$((FAILURES + 1)); }

echo "========================================"
echo "  T10: No references to removed items"
echo "========================================"

# Files and folders removed in the cleanup.
REMOVED_PATHS="23_07_2026.txt report.txt bulletreport.txt conclusion.txt
baseline_flaws_analysis run_exp1.sh run_exp2.sh run_exp2.ps1 run_exp_common.sh
test_exp_numbering.py PLOSHA-RMFR archive References/GuyPLOSHA
dataset/iiot_edge_computing_dataset.csv
dataset/IoTSyn_IIoT_Network_20260404_134500.csv
schemes/plosha_rmfr/exp1_rerun schemes/plosha_rmfr/output
schemes/plosha_rmfr/src/des_engine.cpp schemes/plosha_rmfr/src/plosha.cpp
schemes/plosha_rmfr/src/rmfr.cpp schemes/plosha_rmfr/src/aflto.cpp
schemes/plosha_rmfr/src/fog_node.cpp schemes/plosha_rmfr/src/sensor.cpp
schemes/plosha_rmfr/src/crypto_wrapper.cpp schemes/plosha_rmfr/src/dataset_loader.cpp
schemes/plosha_rmfr/src/ewma_predictor.cpp schemes/plosha_rmfr/src/tests/test_experiment_config.sh"
for p in $REMOVED_PATHS; do
    if [ -e "$p" ]; then FAIL "removed path exists again: $p"; else PASS "absent: $p"; fi
done

# Identifiers removed from the PLOSHA code, the scripts and the plots.
REMOVED_SYMBOLS="skip_native_exp8 skip-native-exp8 BETA_T ECDSA_VERIFY_MS
ABLATION_EPOCHS arch_penalty buffering_delay FOG_POWER_WATTS energy_joules
failed_node_avail recovery_boost boost_factor system_availability
loss_exposure_fraction recovery_frequency convergence_time scheduling_comm_kb
determineFinalAggregate ecdsaVerify clearMicroSlots sensorsForFog
totalReadings setActive isActive runSweep runExp3_FailureRate
runExp4_LossExposure runExp5_RecoveryComm runExp6_AFLTOAblation
computeAverages writeAblationResultsFile writeSchedulingResultsFile
DESEngine CryptoWrapper groupByEpoch teeTransform ExperimentConfig
attestationKeyForSnp"
SEARCH_PATHS="schemes/plosha_rmfr/src run_benchmark.sh run_benchmark_native.sh run_benchmark_snp.sh aws"
for sym in $REMOVED_SYMBOLS; do
    # Exclude this test file itself.
    HITS=$(grep -rnw --include='*.cpp' --include='*.hpp' --include='*.sh' \
               --include='Makefile' -- "$sym" $SEARCH_PATHS \
           | grep -v "tests/test_no_dead_references.sh" || true)
    if [ -n "$HITS" ]; then
        FAIL "removed symbol '$sym' still referenced:"; echo "$HITS" >&2
    else
        PASS "no reference to $sym"
    fi
done

echo ""
if [ "$FAILURES" -eq 0 ]; then echo "ALL PASSED"; exit 0; fi
echo "FAIL — $FAILURES failure(s)"; exit 1
