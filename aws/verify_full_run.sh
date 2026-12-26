#!/bin/bash
# Hard check for a full Exp1-6 AWS run (see aws/launch_full_run.sh).
# Any failure exits 1; a missing file, directory or tool is a failure.
#
# Usage: verify_full_run.sh <results_root>
#   <results_root>/A  extracted results.tgz of the SEV-SNP instance
#   <results_root>/B  extracted results.tgz of the native twin
# Checks:
#   1. both runs finished with EXIT_CODE 0
#   2. both trees contain all six experiment directories, each with
#      run_metadata.txt and every results file that experiment writes
#      (experimentResults() in experiments.cpp), each with at least one data row
#   3. the SEV-SNP tree passes tests/test_tee_hardware_snp.sh (AMD chain,
#      report signature, key binding, debug off, identical measurement, clean
#      commit, negative self-test)
#   4. the native tree has execution_mode: native in every run_metadata.txt and
#      no SNP evidence files
#   5. both trees were produced by the same clean commit
#   6. each tree has its own calibration (A: calibration_snp.txt, B:
#      calibration_native.txt), the two are not byte-identical, and every
#      experiment directory's calibration.txt equals its tree's file
# Env:
#   SNPGUEST   snpguest binary (needed by check 3; Linux only)
#   PLOSHA_EXP_DIRS  experiment directory names (default: the six paper
#                    experiments; same variable as run_benchmark.sh)
set -uo pipefail

FAILURES=0
PASS() { echo "  pass: $1"; }
FAIL() { echo "  FAIL: $1" >&2; FAILURES=$((FAILURES + 1)); }

ROOT="${1:?usage: verify_full_run.sh <results_root>}"
EXP_DIRS="${PLOSHA_EXP_DIRS:-exp1_ablation exp2_scheduling exp3_recovery exp4_granularity exp5_communication exp6_completeness}"
HERE="$(cd "$(dirname "$0")" && pwd)"
SNP_TEST="$HERE/../schemes/plosha_rmfr/src/tests/test_tee_hardware_snp.sh"
A_OUT="$ROOT/A/plosha/schemes/plosha_rmfr"
B_OUT="$ROOT/B/plosha/schemes/plosha_rmfr"

meta() { grep "^$2:" "$1" 2>/dev/null | head -1 | cut -d' ' -f2-; }

# Results files per experiment directory (experimentResults() in
# experiments.cpp). An unknown directory name is a failure, not a skip.
results_files() {
    case "$1" in
        exp1_ablation)      echo "results_scalability.csv results_failure.csv" ;;
        exp2_scheduling)    echo "results.csv" ;;
        exp3_recovery)      echo "results_failure_rate.csv results_crash_timing.csv" ;;
        exp4_granularity)   echo "results.csv" ;;
        exp5_communication) echo "results_sensors.csv results_recovery.csv" ;;
        exp6_completeness)  echo "results.csv" ;;
        *) return 1 ;;
    esac
}

echo "========================================"
echo "  Full-run verification"
echo "  results : $ROOT"
echo "  dirs    : $EXP_DIRS"
echo "========================================"

echo ""
echo "[1] exit codes"
for r in A B; do
    code=$(cat "$ROOT/$r/EXIT_CODE" 2>/dev/null || echo missing)
    [ "$code" = "0" ] && PASS "$r EXIT_CODE=0" || FAIL "$r EXIT_CODE=$code (see $ROOT/$r/run.log)"
done

echo ""
echo "[2] experiment directories and results"
for r in A B; do
    out="$ROOT/$r/plosha/schemes/plosha_rmfr"
    for d in $EXP_DIRS; do
        md="$out/$d/run_metadata.txt"
        if [ ! -d "$out/$d" ]; then FAIL "$r missing $d"; continue; fi
        [ -s "$md" ] && PASS "$r $d/run_metadata.txt" || FAIL "$r missing $d/run_metadata.txt"
        files=$(results_files "$d") || { FAIL "$r $d: unknown experiment directory"; continue; }
        for rf in $files; do
            rc="$out/$d/$rf"; rows=0
            [ -f "$rc" ] && rows=$(tail -n +2 "$rc" | grep -c . || true)
            [ "$rows" -ge 1 ] && PASS "$r $d/$rf: $rows data rows" \
                              || FAIL "$r $d/$rf missing or has no data rows"
        done
    done
done

echo ""
echo "[3] SEV-SNP evidence (test_tee_hardware_snp.sh)"
if [ ! -f "$SNP_TEST" ]; then
    FAIL "missing $SNP_TEST"
elif [ -d "$ROOT/A/parts" ]; then
    # A run split over several instances: every part is checked with the
    # certificates of its own host, and the parts together must cover every
    # experiment. Check (i) requires the same launch measurement from all.
    SEEN=""
    for part in "$ROOT"/A/parts/*/; do
        dirs=$(cat "$part/exp_dirs" 2>/dev/null)
        [ -n "$dirs" ] || { FAIL "no experiments listed for $part"; continue; }
        SEEN="$SEEN $dirs"
        if PLOSHA_EXP_DIRS="$dirs" SNP_CERTS_DIR="$part/snp_certs" bash "$SNP_TEST" "$A_OUT"; then
            PASS "SEV-SNP part $(basename "$part") ($(echo $dirs)) passes test_tee_hardware_snp.sh"
        else
            FAIL "SEV-SNP part $(basename "$part") fails test_tee_hardware_snp.sh"
        fi
    done
    if [ "$(echo $SEEN | tr ' ' '\n' | sort)" = "$(echo $EXP_DIRS | tr ' ' '\n' | sort)" ]; then
        PASS "the SEV-SNP parts cover every experiment exactly once"
    else
        FAIL "the SEV-SNP parts cover '$(echo $SEEN)', expected '$EXP_DIRS'"
    fi
elif PLOSHA_EXP_DIRS="$EXP_DIRS" SNP_CERTS_DIR="$A_OUT/snp_certs" bash "$SNP_TEST" "$A_OUT"; then
    PASS "SEV-SNP tree passes test_tee_hardware_snp.sh"
else
    FAIL "SEV-SNP tree fails test_tee_hardware_snp.sh"
fi

echo ""
echo "[4] native tree: execution_mode native everywhere, no SNP evidence"
NFILES=$(find "$B_OUT" -name run_metadata.txt 2>/dev/null | wc -l)
[ "$NFILES" -ge "$(echo $EXP_DIRS | wc -w)" ] && PASS "$NFILES run_metadata.txt files" \
    || FAIL "only $NFILES run_metadata.txt files under $B_OUT"
while IFS= read -r md; do
    mode=$(meta "$md" execution_mode)
    [ "$mode" = "native" ] || FAIL "execution_mode='$mode' in $md"
done < <(find "$B_OUT" -name run_metadata.txt 2>/dev/null)
EVID=$(find "$B_OUT" \( -name snp_report.bin -o -name snp_pubkey.der \) 2>/dev/null | wc -l)
[ "$EVID" -eq 0 ] && PASS "no SNP evidence files in the native tree" \
    || FAIL "$EVID SNP evidence files found in the native tree"

echo ""
echo "[5] same clean commit"
COMMITS=$(find "$A_OUT" "$B_OUT" -name run_metadata.txt 2>/dev/null \
          | while read -r f; do meta "$f" git_commit; done | sort -u)
N=$(echo "$COMMITS" | sed '/^$/d' | wc -l)
if [ "$N" -eq 1 ] && [[ "$COMMITS" =~ ^[0-9a-f]{7,40}$ ]]; then
    PASS "every run at commit $COMMITS"
else
    FAIL "commits across runs: $(echo $COMMITS)"
fi

echo ""
echo "[6] per-machine calibration"
CAL_A="$A_OUT/calibration_snp.txt"; CAL_B="$B_OUT/calibration_native.txt"
for c in "$CAL_A" "$CAL_B"; do
    [ -s "$c" ] && PASS "present: $c" || FAIL "missing calibration file $c"
done
if [ -s "$CAL_A" ] && [ -s "$CAL_B" ]; then
    if cmp -s "$CAL_A" "$CAL_B"; then
        FAIL "A and B share a byte-identical calibration (must be measured on each machine)"
    else
        PASS "A and B calibrations differ (each measured on its own machine)"
    fi
fi
for pair in "A|$A_OUT|$CAL_A" "B|$B_OUT|$CAL_B"; do
    IFS='|' read -r r out cal <<< "$pair"
    for d in $EXP_DIRS; do
        if [ -s "$out/$d/calibration.txt" ] && [ -s "$cal" ] && cmp -s "$out/$d/calibration.txt" "$cal"; then
            PASS "$r $d/calibration.txt == $(basename "$cal")"
        else
            FAIL "$r $d/calibration.txt missing or differs from $cal"
        fi
    done
done

echo ""
if [ "$FAILURES" -eq 0 ]; then
    echo "FULL RUN VERIFIED"
    exit 0
else
    echo "FAIL — $FAILURES failure(s)"
    exit 1
fi
