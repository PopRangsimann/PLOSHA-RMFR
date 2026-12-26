#!/bin/bash
# T13: SEV-SNP tooling self-test. Runs on any Linux host (no SEV-SNP, no SGX)
# and proves that the SNP runner and checks are consistent and that the
# checks are not false positives. Hard checks only: any failure exits 1.
#
#   [1] run_benchmark_snp.sh draws figures and statistics from the engine
#       results (no standalone baselines), and every script maps the six experiments to
#       the same directories as experimentDir() in experiments.cpp
#   [2] run_benchmark_snp.sh rejects bad options and the retired EPOCHS /
#       EXPERIMENTS variables before it builds or runs anything
#   [3] the real plosha_rmfr binary (--smoke, native) writes
#       results_manifest.txt + .sig signed by the key recorded as
#       attestation_key_der, and tampering with its output is detected
#   [5] aws/verify_full_run.sh on synthetic A (SNP) / B (native) trees passes,
#       and FAILS when a tree lacks its own calibration or both share one
#   [4] test_tee_hardware_snp.sh, driven by a synthetic SEV-SNP evidence set
#       and a stand-in snpguest (TEST DOUBLE: it only accepts reports listed
#       as genuine; the real AMD signature check runs on the SNP instance),
#       PASSES on consistent evidence, runs all its negative self-tests, and
#       FAILS on native output and on a measurement other than the expected
#       one
set -uo pipefail

TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC_DIR="$(cd "$TESTS_DIR/.." && pwd)"
ROOT_DIR="$(cd "$TESTS_DIR/../../../.." && pwd)"
SNP_TEST="$TESTS_DIR/test_tee_hardware_snp.sh"
WORK="$(mktemp -d)"
trap 'rm -rf -- "$WORK"' EXIT

FAILURES=0
PASS() { echo "  pass: $1"; }
FAIL() { echo "  FAIL: $1" >&2; FAILURES=$((FAILURES + 1)); }
meta() { grep "^$2:" "$1" 2>/dev/null | head -1 | cut -d' ' -f2-; }

SIX="exp1_ablation exp2_scheduling exp3_recovery exp4_granularity exp5_communication exp6_completeness"

echo "========================================"
echo "  T13: SEV-SNP tooling self-test"
echo "========================================"

# ---------------------------------------------------------
echo ""
echo "[1] runner consistency"
# ---------------------------------------------------------
# The baselines are variants inside the common engine (tex 3840-3847): the
# runner must not build or run the old standalone baseline programs, and its
# figures and statistics must come from plot_experiments.py and stats.py.
stage3() { sed -n '/^# 3\. Figures and statistics/,/^# 4\. Verification/p' "$1"; }
check_stage3() {  # check_stage3 <stage 3 text>: prints the first violation
    local b=$1
    [ "$(echo "$b" | grep -c .)" -ge 10 ] || { echo "stage 3 not found (markers moved?)"; return; }
    for old in fault_tolerant_workflow robust_iiot fed_dqn ft_serverless_edge generate_plots.py; do
        echo "$b" | grep -q "$old" && { echo "still runs $old"; return; }
    done
    echo "$b" | grep -q 'plots/plot_experiments.py" --results "$OUT"' || { echo "no plot_experiments.py on \$OUT"; return; }
    echo "$b" | grep -q 'plots/stats.py" --results "$OUT"' || { echo "no stats.py on \$OUT"; return; }
    echo "$b" | grep -q 'figures failed' && echo "$b" | grep -q 'statistics failed' || { echo "a failing plot or stats step is not fatal"; return; }
}
# Every third-party module the figure and statistics scripts import must be
# installed by the instance's user-data (python3-<module>), or stage 3 fails
# hours into the AWS run.
missing=""
for m in $(grep -hoE '^(import|from) [a-zA-Z_]+' "$ROOT_DIR/plots/plot_experiments.py" "$ROOT_DIR/plots/stats.py" \
           | awk '{print $2}' | sort -u); do
    python3 -c "import sys; sys.exit(0 if '$m' in sys.stdlib_module_names else 1)" && continue
    grep -qE "python3-$m( |\\|$)" "$ROOT_DIR/aws/user_data.sh.tmpl" || missing="$missing $m"
done
[ -z "$missing" ] && PASS "user-data installs every module the figure and statistics scripts import" \
    || FAIL "user-data does not install python3 module(s):$missing"
S3=$(stage3 "$ROOT_DIR/run_benchmark_snp.sh")
v=$(check_stage3 "$S3")
[ -z "$v" ] && PASS "stage 3 draws the figures and statistics from the engine results, no standalone baselines" \
    || FAIL "stage 3: $v"
# Planted faults: the old standalone baseline call, or a dropped stats step, must be seen.
v=$(check_stage3 "$S3
cd \"\$ROOT_DIR/schemes/fed_dqn/src\"")
[ -n "$v" ] && PASS "planted standalone baseline call is detected ($v)" || FAIL "planted standalone baseline call not detected"
v=$(check_stage3 "$(echo "$S3" | grep -v 'plots/stats.py')")
[ -n "$v" ] && PASS "planted missing stats step is detected ($v)" || FAIL "planted missing stats step not detected"

CPP_DIRS=$(sed -n '/^std::string experimentDir(int e)/,/^}/p' "$SRC_DIR/experiments.cpp" \
           | grep -o 'return "exp[0-9]_[a-z]*"' | cut -d'"' -f2 | tr '\n' ' ')
SNP_DIRS=$(for e in 1 2 3 4 5 6; do
    bash -c "$(sed -n '/^exp_dir() {/,/^}/p' "$ROOT_DIR/run_benchmark_snp.sh"); exp_dir $e"
done | tr '\n' ' ')
RB_DIRS=$(grep -m1 '^PLOSHA_EXP_DIRS=' "$ROOT_DIR/run_benchmark.sh" | cut -d'"' -f2)
DEF_SGX=$(grep -m1 '^SGX_DIRS=' "$TESTS_DIR/test_sgx_provenance.sh" | sed 's/.*:-\(.*\)}"$/\1/')
DEF_SNP=$(grep -m1 '^EXP_DIRS=' "$SNP_TEST" | sed 's/.*:-\(.*\)}"$/\1/')
DEF_VER=$(grep -m1 '^EXP_DIRS=' "$ROOT_DIR/aws/verify_full_run.sh" | sed 's/.*:-\(.*\)}"$/\1/')
for pair in "experiments.cpp experimentDir()|$CPP_DIRS" "run_benchmark_snp.sh exp_dir()|$SNP_DIRS" \
            "run_benchmark.sh PLOSHA_EXP_DIRS|$RB_DIRS" "test_sgx_provenance.sh default|$DEF_SGX" \
            "test_tee_hardware_snp.sh default|$DEF_SNP" "aws/verify_full_run.sh default|$DEF_VER"; do
    name=${pair%%|*}; val=$(echo ${pair#*|})
    [ "$val" = "$SIX" ] && PASS "$name = $SIX" || FAIL "$name = '$val' (expected '$SIX')"
done

# ---------------------------------------------------------
echo ""
echo "[2] run_benchmark_snp.sh rejects bad input before building"
# ---------------------------------------------------------
reject() {  # reject <description> <env...> -- <args...>
    local desc=$1; shift
    local envs=(); while [ "$1" != "--" ]; do envs+=("$1"); shift; done; shift
    local out rc
    out=$(cd "$WORK" && env MODE=native "${envs[@]}" \
          bash "$ROOT_DIR/run_benchmark_snp.sh" "$@" 2>&1); rc=$?
    if [ $rc -ne 0 ] && echo "$out" | grep -q '^ERROR:' && ! echo "$out" | grep -q 'PLOSHA-RMFR build'; then
        PASS "$desc -> $(echo "$out" | grep -m1 '^ERROR:')"
    else
        FAIL "$desc was not rejected up front (rc=$rc): $(echo "$out" | head -3 | tr '\n' ' ')"
    fi
}
reject "--experiment 7"          -- --experiment 7
reject "--experiment 0"          -- --experiment 0
reject "--runs 0"                -- --runs 0
reject "--epochs abc"            -- --epochs abc
reject "--threads without value" -- --threads
reject "unknown --foo"           -- --foo
reject "retired EPOCHS=5"        EPOCHS=5 --
reject "retired EXPERIMENTS=1"   EXPERIMENTS=1 --
reject "MODE=sgx"                MODE=sgx --
reject "retired RUN_BASELINES=0"   RUN_BASELINES=0 --
reject "--threads above physical cores" -- --threads 4096
reject "6 parallel x (cores/6 + 1) threads" -- --threads "$(( ($(lscpu -p=Core,Socket | grep -v '^#' | sort -u | wc -l) / 6) + 1 ))"
# The calibration must be measured at the run's total load (processes x
# threads per process); a calibration at all logical cores overstates costs.
if grep -q -- '--calibrate "$CALIBRATION" --threads "$LOAD_THREADS"' "$ROOT_DIR/run_benchmark_snp.sh" \
   && grep -q 'LOAD_THREADS=$(( THREADS \* CONCURRENT ))' "$ROOT_DIR/run_benchmark_snp.sh" \
   && grep -q '\[ "$CAL_LOAD" = "$LOAD_THREADS" \]' "$ROOT_DIR/run_benchmark_snp.sh"; then
    PASS "runner calibrates at processes x threads and checks load_threads in the file"
else
    FAIL "runner does not calibrate at the run's total load"
fi
if out=$(cd "$WORK" && bash "$ROOT_DIR/run_benchmark_snp.sh" --help 2>&1) && echo "$out" | grep -q -- '--experiment <1-6|all>'; then
    PASS "--help documents --experiment <1-6|all>"
else
    FAIL "--help did not print the usage"
fi

# ---------------------------------------------------------
echo ""
echo "[3] real binary: signed results manifest"
# ---------------------------------------------------------
NATIVE="$WORK/native"
# Two calibrations, as the native twin and the SNP guest would each measure.
CAL_NATIVE="$WORK/cal_native.txt"; CAL_SNP="$WORK/cal_snp.txt"
if ! (cd "$SRC_DIR" && make -s >/dev/null); then
    FAIL "plosha_rmfr build failed"
elif ! "$SRC_DIR/plosha_rmfr" --calibrate "$CAL_NATIVE" > "$WORK/cal1.log" 2>&1 \
     || ! "$SRC_DIR/plosha_rmfr" --calibrate "$CAL_SNP" > "$WORK/cal2.log" 2>&1; then
    FAIL "plosha_rmfr --calibrate failed: $(tail -2 "$WORK/cal1.log" "$WORK/cal2.log" | tr '\n' ' ')"
elif ! "$SRC_DIR/plosha_rmfr" --experiment 2 --smoke --runs 1 --epochs 3 --threads 2 \
        --calibration "$CAL_NATIVE" \
        --dataset "$ROOT_DIR/dataset/plosha_dataset.csv" --output "$NATIVE" > "$WORK/run.log" 2>&1; then
    FAIL "plosha_rmfr --experiment 2 --smoke failed: $(tail -3 "$WORK/run.log" | tr '\n' ' ')"
fi
D="$NATIVE/exp2_scheduling"
p1363_to_der() {  # p1363_to_der <64-byte r||s> <out.der>; fails on any other size
    [ -s "$1" ] && [ "$(wc -c < "$1" | tr -d ' ')" -eq 64 ] || return 1
    local h; h=$(od -An -tx1 -v "$1" | tr -d ' \n')
    printf 'asn1=SEQUENCE:sig\n[sig]\nr=INTEGER:0x%s\ns=INTEGER:0x%s\n' "${h:0:64}" "${h:64:64}" > "$2.cnf"
    openssl asn1parse -genconf "$2.cnf" -out "$2" -noout >/dev/null 2>&1
}
der_to_p1363() {  # der_to_p1363 <DER ECDSA signature> <out r||s>
    openssl asn1parse -inform DER -in "$1" | grep -o 'INTEGER *:[0-9A-F]*' | sed 's/.*://' \
        | while read -r h; do printf '%64s' "$h" | tr ' ' 0; done | xxd -r -p > "$2"
}
check_manifest() {  # check_manifest <dir> <pubkey.der>; prints the failed parts
    local d=$1 key=$2 bad="" der="$WORK/cm.$RANDOM.der"
    { p1363_to_der "$d/results_manifest.sig" "$der" && openssl dgst -sha256 -verify "$key" -keyform DER \
        -signature "$der" "$d/results_manifest.txt" >/dev/null 2>&1; } || bad="$bad signature"
    (cd "$d" && sha256sum -c --strict --quiet results_manifest.txt >/dev/null 2>&1) || bad="$bad hashes"
    local extra
    extra=$(LC_ALL=C comm -13 <(cut -c67- "$d/results_manifest.txt" | LC_ALL=C sort) \
        <(cd "$d" && find . -type f ! -name 'results_manifest.*' | sed 's|^\./||' | LC_ALL=C sort))
    [ -z "$extra" ] || bad="$bad unlisted"
    echo "$bad"
}
if [ -s "$D/run_metadata.txt" ]; then
    MODE=$(meta "$D/run_metadata.txt" execution_mode)
    [ "$MODE" = "native" ] && PASS "execution_mode=native" || FAIL "execution_mode='$MODE' (expected native)"
    N_EVID=$(find "$NATIVE" -name 'snp_*' | wc -l)
    [ "$N_EVID" -eq 0 ] && PASS "no SNP evidence files in native output" || FAIL "$N_EVID SNP evidence files in native output"
    meta "$D/run_metadata.txt" attestation_key_der | xxd -r -p > "$WORK/attkey.der"
    if openssl pkey -pubin -inform DER -in "$WORK/attkey.der" -noout 2>/dev/null; then
        PASS "attestation_key_der parses as a public key"
    else
        FAIL "attestation_key_der is not a DER public key"
    fi
    SIGLEN=$(wc -c < "$D/results_manifest.sig" | tr -d ' ')
    [ "$SIGLEN" -eq 64 ] && PASS "results_manifest.sig is 64 bytes (P1363 r||s)" \
        || FAIL "results_manifest.sig is $SIGLEN bytes (expected 64, P1363)"
    cmp -s "$D/calibration.txt" "$CAL_NATIVE" && PASS "calibration.txt is a byte copy of the --calibration file" \
        || FAIL "calibration.txt missing or differs from the --calibration file"
    for f in results.csv run_metadata.txt epoch_records.csv audit.csv calibration.txt; do
        grep -q "  $f\$" "$D/results_manifest.txt" 2>/dev/null && PASS "manifest lists $f" \
            || FAIL "manifest does not list $f"
    done
    R=$(check_manifest "$D" "$WORK/attkey.der")
    [ -z "$R" ] && PASS "manifest signature, hashes and file list verify with attestation_key_der" \
        || FAIL "genuine output fails manifest checks:$R"

    # Negatives on copies of the real output.
    neg() {  # neg <desc> <expected failure> <dir>
        local r; r=$(check_manifest "$3" "$WORK/attkey.der")
        [[ " $r " == *" $2 "* ]] && PASS "$1 is detected ($2)" || FAIL "$1 not detected (got:${r:- none})"
    }
    cp -r "$D" "$WORK/n1"; sed -i '2s/^./X/' "$WORK/n1/results.csv"; neg "edited results.csv" hashes "$WORK/n1"
    cp -r "$D" "$WORK/n2"; echo x > "$WORK/n2/extra.csv"; neg "unlisted file" unlisted "$WORK/n2"
    cp -r "$D" "$WORK/n3"; echo "planted" >> "$WORK/n3/results.csv"
    (cd "$WORK/n3" && grep -v '  results.csv$' results_manifest.txt > m && sha256sum results.csv >> m && mv m results_manifest.txt)
    neg "re-hashed manifest without re-signing" signature "$WORK/n3"
    openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 2>/dev/null \
        | openssl pkey -pubout -outform DER -out "$WORK/otherkey.der" 2>/dev/null
    R=$(check_manifest "$D" "$WORK/otherkey.der")
    [[ " $R " == *" signature "* ]] && PASS "signature does not verify with an unrelated key" \
        || FAIL "signature verified with an unrelated key"
else
    FAIL "no run_metadata.txt in $D"
fi

# Planted faults in the C++ manifest writer: a scratch build that leaves a
# file out, and one that signs with a key other than attestationKey(), must
# each be caught. A substitution that no longer applies is itself a failure.
plant() {  # plant <desc> <perl substitution> <expected failure>
    local w="$WORK/plant_$4"
    mkdir -p "$w"; cp "$SRC_DIR"/*.cpp "$SRC_DIR"/*.hpp "$SRC_DIR/Makefile" "$w/"
    perl -0pi -e "$2" "$w/provenance.cpp"
    if cmp -s "$SRC_DIR/provenance.cpp" "$w/provenance.cpp"; then
        FAIL "planted fault '$1' no longer applies to provenance.cpp"; return
    fi
    if ! (cd "$w" && make -s GIT_COMMIT=planted >/dev/null 2>&1); then
        FAIL "planted fault '$1' does not compile"; return
    fi
    "$w/plosha_rmfr" --experiment 2 --smoke --runs 1 --epochs 3 --threads 2 \
        --dataset "$ROOT_DIR/dataset/plosha_dataset.csv" --output "$w/out" >/dev/null 2>&1 \
        || { FAIL "planted build '$1' did not run"; return; }
    local pd="$w/out/exp2_scheduling"
    meta "$pd/run_metadata.txt" attestation_key_der | xxd -r -p > "$w/key.der"
    local r; r=$(check_manifest "$pd" "$w/key.der")
    [[ " $r " == *" $3 "* ]] && PASS "planted fault '$1' is detected ($3)" \
        || FAIL "planted fault '$1' not detected (got:${r:- none})"
}
plant "manifest omits results.csv" \
    's/if \(rel == kResultsManifest \|\| rel == kResultsManifestSig\) continue;/if (rel == kResultsManifest || rel == kResultsManifestSig || rel == "results.csv") continue;/' \
    unlisted 1
plant "manifest signed with another key" \
    's/attestationKey\(\)\.sign\(bytes\)/SigningKey().sign(bytes)/' \
    signature 2

# ---------------------------------------------------------
echo ""
echo "[4] test_tee_hardware_snp.sh on synthetic SEV-SNP evidence"
# ---------------------------------------------------------
# Stand-in snpguest (TEST DOUBLE). verify attestation accepts only reports
# whose SHA-256 is listed in $FAKE_GENUINE, so a changed report is rejected
# the way the real AMD signature check rejects it.
FAKEBIN="$WORK/fakebin"; mkdir -p "$FAKEBIN"
export FAKE_GENUINE="$WORK/genuine_reports.txt"; : > "$FAKE_GENUINE"
cat > "$FAKEBIN/snpguest" <<'FAKE'
#!/bin/bash
case "$1 $2" in
  "--version "*) echo "snpguest TEST-DOUBLE" ;;
  "fetch ca") echo ark > "$4/ark.pem"; echo asvk > "$4/asvk.pem" ;;
  "verify certs") echo "certs ok (test double)" ;;
  "verify attestation")
     h=$(sha256sum "$4" | cut -c1-64)
     grep -qx "$h" "$FAKE_GENUINE" && echo "report ok (test double)" || { echo "report signature invalid" >&2; exit 1; } ;;
  *) echo "unsupported: $*" >&2; exit 2 ;;
esac
FAKE
chmod +x "$FAKEBIN/snpguest"

MEAS=$(openssl rand -hex 48)
SYN="$WORK/syn"; mkdir -p "$SYN/snp_certs"; echo vlek > "$SYN/snp_certs/vlek.pem"
printf '# synthetic\nmeasurement: %s\n' "$MEAS" > "$WORK/expected.txt"

make_snp_dir() {  # make_snp_dir <native exp dir> <dest> <calibration>: synthetic SNP evidence
    local src=$1 d=$2
    cp -r "$src" "$d"; rm -f "$d/results_manifest.txt" "$d/results_manifest.sig"
    cp "$3" "$d/calibration.txt"; cp "$3" "$(dirname "$d")/calibration_snp.txt"
    openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$WORK/priv.pem" 2>/dev/null
    openssl pkey -in "$WORK/priv.pem" -pubout -outform DER -out "$d/snp_pubkey.der" 2>/dev/null
    local rd; rd=$(openssl dgst -sha512 -binary "$d/snp_pubkey.der" | xxd -p | tr -d '\n')
    perl -e '
        my ($rd, $meas) = @ARGV;
        my $r = "\0" x 1184;
        substr($r, 8, 8)   = pack("Q<", 0x30000);      # policy, DEBUG bit 19 clear
        substr($r, 48, 4)  = pack("L<", 0);            # VMPL 0
        substr($r, 80, 64) = pack("H*", $rd);          # report_data
        substr($r, 144, 48) = pack("H*", $meas);       # measurement
        binmode STDOUT; print $r;' "$rd" "$MEAS" > "$d/snp_report.bin"
    sha256sum "$d/snp_report.bin" | cut -c1-64 >> "$FAKE_GENUINE"
    local keyhex; keyhex=$(xxd -p "$d/snp_pubkey.der" | tr -d '\n')
    sed -i -e 's/^execution_mode: .*/execution_mode: sev-snp/' \
           -e "s/^attestation_key_der: .*/attestation_key_der: $keyhex/" \
           -e 's/^git_commit: .*/git_commit: 0123abc/' "$d/run_metadata.txt"
    cat >> "$d/run_metadata.txt" <<META
snp_measurement: $MEAS
snp_policy: 0x30000
snp_vmpl: 0
snp_report_data: $rd
attestation_latency_us: 1234.5
META
    (cd "$d" && find . -type f | sed 's|^\./||' | LC_ALL=C sort | xargs sha256sum > "$WORK/m.txt" \
        && mv "$WORK/m.txt" results_manifest.txt)
    openssl dgst -sha256 -sign "$WORK/priv.pem" -out "$WORK/sig.der" "$d/results_manifest.txt"
    der_to_p1363 "$WORK/sig.der" "$d/results_manifest.sig"   # crypto.hpp writes r||s
}

run_snp_test() {  # run_snp_test <output dir> <expected file> <log>; returns its exit code
    PATH="$FAKEBIN:$PATH" SNPGUEST="$FAKEBIN/snpguest" PLOSHA_EXP_DIRS=exp2_scheduling \
        SNP_CERTS_DIR="$SYN/snp_certs" EXPECTED_MEASUREMENT_FILE="$2" \
        bash "$SNP_TEST" "$1" > "$3" 2>&1
}

if [ -d "$D" ]; then
    make_snp_dir "$D" "$SYN/exp2_scheduling" "$CAL_SNP"
    if run_snp_test "$SYN" "$WORK/expected.txt" "$WORK/syn.log"; then
        PASS "consistent synthetic evidence: test_tee_hardware_snp.sh exits 0"
    else
        FAIL "consistent synthetic evidence rejected:"; grep 'FAIL' "$WORK/syn.log" >&2
    fi
    for c in "(g) snp_pubkey.der == attestation_key_der" "(h) results_manifest.sig (P1363) verifies" \
             "(j) calibration.txt == calibration_snp.txt" \
             "calibration other than the tree's own is rejected" \
             "signature that is not 64-byte P1363 is rejected" \
             "(h) every listed hash matches" "(h) no unlisted files" "(i) measurement == expected" \
             "flipped byte in snp_report.bin is rejected" "mismatched snp_pubkey.der is rejected" \
             "mismatched attestation_key_der in run_metadata.txt is rejected" \
             "changed byte in a results file is rejected" "unlisted file in the experiment directory is rejected" \
             "re-hashed manifest without a new signature is rejected" \
             "measurement different from the expected value is rejected"; do
        grep -qF "pass: $c" "$WORK/syn.log" && PASS "snp test reports: $c" || FAIL "snp test did not report: $c"
    done

    # Same evidence, different expected measurement -> must FAIL on (i).
    printf 'measurement: %s\n' "$(openssl rand -hex 48)" > "$WORK/expected_other.txt"
    if run_snp_test "$SYN" "$WORK/expected_other.txt" "$WORK/syn_other.log"; then
        FAIL "evidence passed against a different expected measurement"
    elif grep -q 'FAIL: (i) measurement' "$WORK/syn_other.log"; then
        PASS "different expected measurement -> exit 1 with (i) failure"
    else
        FAIL "different expected measurement failed, but not on check (i)"
    fi

    # Native output (no evidence) -> must FAIL.
    mkdir -p "$WORK/nat/snp_certs"; cp -r "$D" "$WORK/nat/"; echo vlek > "$WORK/nat/snp_certs/vlek.pem"
    if run_snp_test "$WORK/nat" "$WORK/expected.txt" "$WORK/nat.log"; then
        FAIL "native output passed test_tee_hardware_snp.sh"
    else
        PASS "native output -> test_tee_hardware_snp.sh exits 1 ($(grep -m1 'FAIL:' "$WORK/nat.log" | sed 's/^ *//'))"
    fi
else
    FAIL "no native output to build synthetic evidence from"
fi

# ---------------------------------------------------------
echo ""
echo "[5] aws/verify_full_run.sh on synthetic A/B trees"
# ---------------------------------------------------------
VFR="$ROOT_DIR/aws/verify_full_run.sh"
build_trees() {  # build_trees <root>: A = synthetic SNP tree, B = native tree
    local r=$1
    mkdir -p "$r/A/plosha/schemes" "$r/B/plosha/schemes/plosha_rmfr"
    cp -r "$SYN" "$r/A/plosha/schemes/plosha_rmfr"
    cp -r "$D" "$r/B/plosha/schemes/plosha_rmfr/"
    cp "$CAL_NATIVE" "$r/B/plosha/schemes/plosha_rmfr/calibration_native.txt"
    sed -i 's/^git_commit: .*/git_commit: 0123abc/' "$r/B/plosha/schemes/plosha_rmfr/exp2_scheduling/run_metadata.txt"
    echo 0 > "$r/A/EXIT_CODE"; echo 0 > "$r/B/EXIT_CODE"
}
run_vfr() {  # run_vfr <root> <log>
    PATH="$FAKEBIN:$PATH" SNPGUEST="$FAKEBIN/snpguest" PLOSHA_EXP_DIRS=exp2_scheduling \
        EXPECTED_MEASUREMENT_FILE="$WORK/expected.txt" bash "$VFR" "$1" > "$2" 2>&1
}
if [ -d "$SYN/exp2_scheduling" ] && ! cmp -s "$CAL_NATIVE" "$CAL_SNP"; then
    build_trees "$WORK/vfr_ok"
    if run_vfr "$WORK/vfr_ok" "$WORK/vfr_ok.log" && grep -q '^FULL RUN VERIFIED' "$WORK/vfr_ok.log"; then
        PASS "consistent A/B trees: FULL RUN VERIFIED"
    else
        FAIL "consistent A/B trees rejected:"; grep 'FAIL' "$WORK/vfr_ok.log" >&2
    fi
    build_trees "$WORK/vfr_nocal"; rm "$WORK/vfr_nocal/B/plosha/schemes/plosha_rmfr/calibration_native.txt"
    if run_vfr "$WORK/vfr_nocal" "$WORK/vfr_nocal.log"; then FAIL "B without its calibration passed"
    elif grep -q 'FAIL: missing calibration file' "$WORK/vfr_nocal.log"; then PASS "B without its calibration -> FAIL [6]"
    else FAIL "B without its calibration failed, but not on check [6]"; fi
    build_trees "$WORK/vfr_shared"; B_OUT="$WORK/vfr_shared/B/plosha/schemes/plosha_rmfr"
    cp "$CAL_SNP" "$B_OUT/calibration_native.txt"; cp "$CAL_SNP" "$B_OUT/exp2_scheduling/calibration.txt"
    if run_vfr "$WORK/vfr_shared" "$WORK/vfr_shared.log"; then FAIL "A and B sharing one calibration passed"
    elif grep -q 'FAIL: A and B share a byte-identical calibration' "$WORK/vfr_shared.log"; then
        PASS "A and B sharing one calibration -> FAIL [6]"
    else FAIL "shared calibration failed, but not on the byte-identical check"; fi
    build_trees "$WORK/vfr_stale"; echo "# other" >> "$WORK/vfr_stale/B/plosha/schemes/plosha_rmfr/calibration_native.txt"
    if run_vfr "$WORK/vfr_stale" "$WORK/vfr_stale.log"; then FAIL "experiment run with a different calibration passed"
    elif grep -q 'FAIL: B exp2_scheduling/calibration.txt missing or differs' "$WORK/vfr_stale.log"; then
        PASS "experiment calibration.txt != tree calibration -> FAIL [6]"
    else FAIL "stale calibration failed, but not on the per-directory check"; fi

    # A split run: the SEV-SNP parts carry their own host certificates.
    split_tree() {  # split_tree <root> <exp_dirs of the one part>
        build_trees "$1"; mkdir -p "$1/A/parts/A1"
        mv "$1/A/plosha/schemes/plosha_rmfr/snp_certs" "$1/A/parts/A1/"
        echo "$2" > "$1/A/parts/A1/exp_dirs"
    }
    split_tree "$WORK/vfr_split" exp2_scheduling
    if run_vfr "$WORK/vfr_split" "$WORK/vfr_split.log" && grep -q 'pass: SEV-SNP part A1' "$WORK/vfr_split.log"; then
        PASS "split A tree with per-part certificates: FULL RUN VERIFIED"
    else
        FAIL "split A tree rejected:"; grep 'FAIL' "$WORK/vfr_split.log" >&2
    fi
    split_tree "$WORK/vfr_twice" exp2_scheduling; cp -r "$WORK/vfr_twice/A/parts/A1" "$WORK/vfr_twice/A/parts/A2"
    if run_vfr "$WORK/vfr_twice" "$WORK/vfr_twice.log"; then FAIL "an experiment listed by two parts passed"
    elif grep -q "FAIL: the SEV-SNP parts cover" "$WORK/vfr_twice.log"; then PASS "an experiment listed by two parts -> FAIL [3]"
    else FAIL "an experiment listed by two parts failed, but not on the coverage check"; fi
else
    FAIL "cannot build A/B trees (no synthetic SNP dir, or the two calibrations are identical)"
fi

# ---------------------------------------------------------
echo ""
echo "[6] aws/launch_full_run.sh merge (one run split over three instances per platform)"
# ---------------------------------------------------------
LFR="$ROOT_DIR/aws/launch_full_run.sh"
build_parts() {  # build_parts <state dir>
    local st=$1 part mode o e
    mkdir -p "$st"; echo "A1 A2 A3 B1 B2 B3" > "$st/roles"
    for part in A1 A2 A3 B1 B2 B3; do
        case "$part" in A*) mode=snp ;; *) mode=native ;; esac
        o="$st/results/$part/plosha/schemes/plosha_rmfr"; mkdir -p "$o/snp_certs"
        echo 0 > "$st/results/$part/EXIT_CODE"; echo "costs $mode" > "$o/calibration_$mode.txt"
        echo "$part" > "$o/snp_certs/vlek.pem"
        case "$part" in ?1) e="exp3_recovery" ;; ?2) e="exp2_scheduling exp5_communication" ;;
            *) e="exp1_ablation exp4_granularity exp6_completeness" ;; esac
        for d in $e; do mkdir -p "$o/$d"; echo "$part" > "$o/$d/results.csv"; done
    done
}
merge_run() { STATE_DIR="$1" bash "$LFR" merge > "$1.log" 2>&1; }
build_parts "$WORK/m_ok"
if merge_run "$WORK/m_ok" && [ "$(ls "$WORK/m_ok/results/A/plosha/schemes/plosha_rmfr" | grep -c '^exp')" -eq 6 ] \
   && [ "$(ls "$WORK/m_ok/results/B/plosha/schemes/plosha_rmfr" | grep -c '^exp')" -eq 6 ] \
   && [ "$(cat "$WORK/m_ok/results/A/parts/A2/snp_certs/vlek.pem")" = A2 ] && [ "$(cat "$WORK/m_ok/results/A/EXIT_CODE")" = 0 ]; then
    PASS "three parts per platform merge into complete A and B trees"
else FAIL "merge of three parts:"; cat "$WORK/m_ok.log" >&2; fi
build_parts "$WORK/m_cal"; echo other > "$WORK/m_cal/results/A3/plosha/schemes/plosha_rmfr/calibration_snp.txt"
if merge_run "$WORK/m_cal"; then FAIL "parts with different calibrations merged"
elif grep -q "A3 has another calibration" "$WORK/m_cal.log"; then PASS "parts with different calibrations are refused"
else FAIL "different calibrations refused for another reason"; fi
build_parts "$WORK/m_dup"; mkdir "$WORK/m_dup/results/B2/plosha/schemes/plosha_rmfr/exp3_recovery"
if merge_run "$WORK/m_dup"; then FAIL "an experiment in two parts merged"
elif grep -q "exp3_recovery is in more than one part" "$WORK/m_dup.log"; then PASS "an experiment in two parts is refused"
else FAIL "duplicate experiment refused for another reason"; fi
build_parts "$WORK/m_exit"; echo 1 > "$WORK/m_exit/results/A2/EXIT_CODE"
if merge_run "$WORK/m_exit" && [ "$(cat "$WORK/m_exit/results/A/EXIT_CODE")" = 1 ]; then
    PASS "a failed part makes the merged exit code nonzero"
else FAIL "the exit code of a failed part was lost"; fi

echo ""
if [ "$FAILURES" -eq 0 ]; then echo "ALL PASSED"; exit 0; fi
echo "FAIL — $FAILURES failure(s)"; exit 1
