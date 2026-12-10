#!/bin/bash
# T8-SNP: Verify that every PLOSHA experiment ran inside a genuine AMD SEV-SNP
# guest and that the evidence cannot be forged. Hard checks only: any failure
# exits 1, and a missing file or tool is a failure, never a skip.
#
# Run AFTER run_benchmark_snp.sh. For every experiment directory:
#   (a) run_metadata.txt execution_mode == sev-snp
#   (b) snpguest verify certs (ARK -> ASVK -> VLEK, ARK/ASVK fetched fresh from
#       AMD KDS) and snpguest verify attestation pass on snp_report.bin
#   (c) report_data == SHA-512(snp_pubkey.der), recomputed with openssl, and the
#       metadata fields equal the fields parsed from the signed report
#   (d) guest policy DEBUG bit (bit 19) is 0
#   (e) the launch measurement is identical across all experiment directories
#   (f) git_commit is a real commit hash without -dirty
#   (g) snp_pubkey.der is byte-identical to attestation_key_der in
#       run_metadata.txt, i.e. the report binds the process attestation key
#       (crypto.hpp attestationKeyDER()) that the experiment recorded
#   (h) results_manifest.sig verifies over results_manifest.txt with
#       snp_pubkey.der, every hash in the manifest matches its file, and every
#       file in the directory (except the manifest and its signature) is listed:
#       the results were written by the attested process and not changed since
#       The signature is IEEE P1363 r||s (64 bytes, crypto.hpp kSigBytes);
#       it is converted to DER for openssl, and any other size fails
#   (i) the launch measurement equals the expected value in
#       aws/expected_measurement.txt
#   (j) calibration.txt (listed in the manifest) is byte-identical to the
#       tree's own <output_dir>/calibration_snp.txt, measured on this guest
# Then a negative self-test: copies with one flipped byte in snp_report.bin, a
# different public key, a different attestation_key_der in run_metadata.txt,
# one changed byte in a results file, an extra unlisted file, a manifest whose
# hashes were updated without re-signing, and a different expected
# measurement must each FAIL, so the checks above are shown to reject forged
# evidence (no false positives).
#
# Usage: test_tee_hardware_snp.sh [output_dir]
#   output_dir defaults to the plosha_rmfr results root.
# Env:
#   SNPGUEST       path to the snpguest binary (default: snpguest on PATH, then
#                  ~/snpguest/target/release/snpguest)
#   SNP_PROCESSOR  AMD processor family for the KDS CA chain (default: milan)
#   SNP_CERTS_DIR  directory holding vlek.pem from the host
#                  (default: <output_dir>/snp_certs)
#   PLOSHA_EXP_DIRS  experiment directories to check (default: all six paper
#                    experiments; same variable as run_benchmark.sh)
#   EXPECTED_MEASUREMENT_FILE  file with a "measurement: <96 hex>" line
#                    (default: <repo>/aws/expected_measurement.txt)
#   CALIBRATION_FILE the run's calibration (default:
#                    <output_dir>/calibration_snp.txt)
set -uo pipefail

FAILURES=0
PASS() { echo "  pass: $1"; }
FAIL() { echo "  FAIL: $1" >&2; FAILURES=$((FAILURES + 1)); }

TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
OUTPUT_DIR="${1:-$(cd "$TESTS_DIR/../.." && pwd)}"
SNP_PROCESSOR="${SNP_PROCESSOR:-milan}"
SNP_CERTS_DIR="${SNP_CERTS_DIR:-$OUTPUT_DIR/snp_certs}"
EXP_DIRS="${PLOSHA_EXP_DIRS:-exp1_ablation exp2_scheduling exp3_recovery exp4_granularity exp5_communication exp6_completeness}"
EXPECTED_MEASUREMENT_FILE="${EXPECTED_MEASUREMENT_FILE:-$(cd "$TESTS_DIR/../../../.." && pwd)/aws/expected_measurement.txt}"
MANIFEST=results_manifest.txt
MANIFEST_SIG=results_manifest.sig
CALIBRATION_FILE="${CALIBRATION_FILE:-$OUTPUT_DIR/calibration_snp.txt}"

if [ -z "${SNPGUEST:-}" ]; then
    SNPGUEST="$(command -v snpguest || true)"
    [ -z "$SNPGUEST" ] && [ -x "$HOME/snpguest/target/release/snpguest" ] && \
        SNPGUEST="$HOME/snpguest/target/release/snpguest"
fi

# ATTESTATION_REPORT layout (AMD SEV-SNP ABI): offsets and sizes in bytes.
REPORT_SIZE=1184
OFF_POLICY=8;        LEN_POLICY=8
OFF_VMPL=48;         LEN_VMPL=4
OFF_REPORT_DATA=80;  LEN_REPORT_DATA=64
OFF_MEASUREMENT=144; LEN_MEASUREMENT=48
POLICY_DEBUG_BIT=19

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

p1363_to_der() {  # p1363_to_der <64-byte r||s> <out.der>; fails on any other size
    [ -s "$1" ] && [ "$(wc -c < "$1" | tr -d ' ')" -eq 64 ] || return 1
    local h; h=$(od -An -tx1 -v "$1" | tr -d ' \n')
    printf 'asn1=SEQUENCE:sig\n[sig]\nr=INTEGER:0x%s\ns=INTEGER:0x%s\n' "${h:0:64}" "${h:64:64}" > "$2.cnf"
    openssl asn1parse -genconf "$2.cnf" -out "$2" -noout >/dev/null 2>&1
}
hexbytes() { od -An -tx1 -v -j "$2" -N "$3" "$1" | tr -d ' \n'; }
meta() { grep "^$2:" "$1" 2>/dev/null | head -1 | cut -d' ' -f2-; }

echo "========================================"
echo "  T8-SNP: AMD SEV-SNP hardware evidence"
echo "  output_dir : $OUTPUT_DIR"
echo "  certs_dir  : $SNP_CERTS_DIR"
echo "  snpguest   : ${SNPGUEST:-<not found>}"
echo "  processor  : $SNP_PROCESSOR"
echo "========================================"

# ---------------------------------------------------------
# Tools and the AMD certificate chain
# ---------------------------------------------------------
echo ""
echo "[setup] tools and certificate chain"
TOOLS_OK=1
if [ -n "${SNPGUEST:-}" ] && [ -x "$SNPGUEST" ]; then
    PASS "snpguest: $("$SNPGUEST" --version 2>&1 | head -1)"
else
    FAIL "snpguest not found (set SNPGUEST)"; TOOLS_OK=0
fi
for t in openssl od cmp sha256sum find; do
    command -v "$t" >/dev/null || { FAIL "$t not found"; TOOLS_OK=0; }
done

CA_DIR="$WORK/ca"
mkdir -p "$CA_DIR"
if [ "$TOOLS_OK" -eq 1 ]; then
    if "$SNPGUEST" fetch ca pem "$CA_DIR" "$SNP_PROCESSOR" --endorser vlek >"$WORK/fetch.log" 2>&1 \
       && [ -s "$CA_DIR/ark.pem" ] && [ -s "$CA_DIR/asvk.pem" ]; then
        PASS "ARK + ASVK fetched from AMD KDS ($SNP_PROCESSOR)"
    else
        FAIL "could not fetch ARK/ASVK from AMD KDS: $(tr '\n' ' ' < "$WORK/fetch.log")"
        TOOLS_OK=0
    fi
fi
if [ -s "$SNP_CERTS_DIR/vlek.pem" ]; then
    cp "$SNP_CERTS_DIR/vlek.pem" "$CA_DIR/vlek.pem"
    PASS "VLEK from host: $SNP_CERTS_DIR/vlek.pem"
else
    FAIL "missing $SNP_CERTS_DIR/vlek.pem (run_benchmark_snp.sh saves it)"
    TOOLS_OK=0
fi
EXPECTED_MEASUREMENT=$(grep -m1 '^measurement:' "$EXPECTED_MEASUREMENT_FILE" 2>/dev/null \
                       | cut -d' ' -f2- | tr -d ' \r')
if [[ "$EXPECTED_MEASUREMENT" =~ ^[0-9a-f]{96}$ ]]; then
    PASS "expected measurement $EXPECTED_MEASUREMENT ($EXPECTED_MEASUREMENT_FILE)"
else
    FAIL "no valid 'measurement: <96 hex>' line in $EXPECTED_MEASUREMENT_FILE"
fi

# ---------------------------------------------------------
# check_dir <exp_dir>: all per-directory checks. Sets DIR_FAILS (count) and
# FAILED_CHECKS (names of the checks that failed) for the negative self-test.
# ---------------------------------------------------------
DIR_FAILS=0
FAILED_CHECKS=""
dfail() { FAIL "$2  [$1]"; DIR_FAILS=$((DIR_FAILS + 1)); FAILED_CHECKS="$FAILED_CHECKS $1"; }

check_dir() {
    local d="$1" md="$1/run_metadata.txt" rep="$1/snp_report.bin" key="$1/snp_pubkey.der"
    DIR_FAILS=0
    FAILED_CHECKS=""

    for f in "$md" "$rep" "$key"; do
        [ -s "$f" ] || dfail files "missing or empty $f"
    done
    [ "$DIR_FAILS" -eq 0 ] || return 0

    # (a) execution mode
    local mode; mode="$(meta "$md" execution_mode)"
    if [ "$mode" = "sev-snp" ]; then PASS "(a) execution_mode=sev-snp"
    else dfail mode "(a) execution_mode='$mode' (expected sev-snp)"; fi

    local size; size=$(wc -c < "$rep" | tr -d ' ')
    if [ "$size" -eq "$REPORT_SIZE" ]; then PASS "report size $size bytes"
    else dfail size "report size $size (expected $REPORT_SIZE)"; fi

    # (b) certificate chain and report signature
    if [ "$TOOLS_OK" -eq 1 ]; then
        local out
        if out=$("$SNPGUEST" verify certs "$CA_DIR" 2>&1); then
            PASS "(b) verify certs: $(echo "$out" | tr '\n' ' ')"
        else
            dfail certs "(b) verify certs failed: $(echo "$out" | tr '\n' ' ')"
        fi
        if out=$("$SNPGUEST" verify attestation "$CA_DIR" "$rep" 2>&1); then
            PASS "(b) verify attestation: $(echo "$out" | tr '\n' ' ')"
        else
            dfail attestation "(b) verify attestation failed: $(echo "$out" | tr '\n' ' ')"
        fi
    else
        dfail attestation "(b) cannot verify: tools or certificates unavailable"
    fi

    # (c) key binding: report_data == SHA-512(public key)
    local rd want
    rd=$(hexbytes "$rep" $OFF_REPORT_DATA $LEN_REPORT_DATA)
    want=$(openssl dgst -sha512 -binary "$key" | od -An -tx1 -v | tr -d ' \n')
    if [ -n "$want" ] && [ "$rd" = "$want" ]; then
        PASS "(c) report_data == SHA-512(snp_pubkey.der)"
    else
        dfail binding "(c) report_data $rd != SHA-512(key) $want"
    fi
    if openssl pkey -pubin -inform DER -in "$key" -noout 2>/dev/null; then
        PASS "(c) snp_pubkey.der parses as a public key"
    else
        dfail binding "(c) snp_pubkey.der is not a valid DER public key"
    fi

    # Metadata must agree with the signed report (no hand-edited fields).
    local meas pol vmpl
    meas=$(hexbytes "$rep" $OFF_MEASUREMENT $LEN_MEASUREMENT)
    pol=$(od -An -tu8 -v -j $OFF_POLICY -N $LEN_POLICY "$rep" | tr -d ' \n')
    vmpl=$(od -An -tu4 -v -j $OFF_VMPL -N $LEN_VMPL "$rep" | tr -d ' \n')
    [ "$(meta "$md" snp_measurement)" = "$meas" ] && PASS "metadata snp_measurement matches report" \
        || dfail metadata "metadata snp_measurement '$(meta "$md" snp_measurement)' != report $meas"
    [ "$(meta "$md" snp_report_data)" = "$rd" ] && PASS "metadata snp_report_data matches report" \
        || dfail metadata "metadata snp_report_data != report"
    [ "$(meta "$md" snp_vmpl)" = "$vmpl" ] && PASS "metadata snp_vmpl=$vmpl matches report" \
        || dfail metadata "metadata snp_vmpl '$(meta "$md" snp_vmpl)' != report $vmpl"
    [ "$(printf '0x%x' "$pol")" = "$(meta "$md" snp_policy)" ] && PASS "metadata snp_policy=$(meta "$md" snp_policy) matches report" \
        || dfail metadata "metadata snp_policy '$(meta "$md" snp_policy)' != report $(printf '0x%x' "$pol")"
    local lat; lat="$(meta "$md" attestation_latency_us)"
    if [[ "$lat" =~ ^[0-9]+(\.[0-9]+)?(e[+-]?[0-9]+)?$ ]]; then PASS "attestation_latency_us=$lat"
    else dfail metadata "attestation_latency_us missing or not a number: '$lat'"; fi

    # (d) debug disabled
    if [ -n "$pol" ] && [ $(( (pol >> POLICY_DEBUG_BIT) & 1 )) -eq 0 ]; then
        PASS "(d) policy $(printf '0x%x' "$pol"): DEBUG bit 19 = 0"
    else
        dfail policy "(d) policy '$pol': DEBUG bit set or unreadable"
    fi

    # (f) clean, real commit
    local commit; commit="$(meta "$md" git_commit)"
    if [[ "$commit" =~ ^[0-9a-f]{7,40}$ ]]; then PASS "(f) git_commit=$commit (clean)"
    else dfail commit "(f) git_commit='$commit' (must be a clean commit hash, not -dirty/unknown)"; fi

    # (g) the attested key is the attestation key the experiment recorded
    local keyhex mdkey
    keyhex=$(od -An -tx1 -v "$key" | tr -d ' \n')
    mdkey="$(meta "$md" attestation_key_der)"
    if [ -n "$keyhex" ] && [ "$keyhex" = "$mdkey" ]; then
        PASS "(g) snp_pubkey.der == attestation_key_der in run_metadata.txt"
    else
        dfail keymeta "(g) snp_pubkey.der ${keyhex:-<empty>} != attestation_key_der '${mdkey:-<missing>}'"
    fi

    # (h) signed results manifest
    local man="$d/$MANIFEST" sig="$d/$MANIFEST_SIG"
    if [ ! -s "$man" ] || [ ! -s "$sig" ]; then
        dfail manifest "(h) missing $MANIFEST or $MANIFEST_SIG in $d"
    else
        local sigder="$WORK/sig.$$.$RANDOM.der"
        if ! p1363_to_der "$sig" "$sigder"; then
            dfail mansig "(h) $MANIFEST_SIG is not a 64-byte P1363 r||s signature"
        elif openssl dgst -sha256 -verify "$key" -keyform DER -signature "$sigder" "$man" >/dev/null 2>&1; then
            PASS "(h) $MANIFEST_SIG (P1363) verifies with snp_pubkey.der"
        else
            dfail mansig "(h) $MANIFEST_SIG does not verify over $MANIFEST with snp_pubkey.der"
        fi
        local badfmt; badfmt=$(grep -cvE '^[0-9a-f]{64}  [^ ].*$' "$man" || true)
        if [ "$badfmt" -eq 0 ]; then PASS "(h) manifest: $(wc -l < "$man" | tr -d ' ') well-formed entries"
        else dfail manifest "(h) manifest has $badfmt malformed lines"; fi
        local hc
        if hc=$(cd "$d" && sha256sum -c --strict --quiet "$MANIFEST" 2>&1); then
            PASS "(h) every listed hash matches the file on disk"
        else
            dfail manifest "(h) hash mismatch: $(echo "$hc" | tr '\n' ' ')"
        fi
        local listed ondisk extra
        listed=$(cut -c67- "$man" | LC_ALL=C sort)
        ondisk=$(cd "$d" && find . -type f ! -path "./$MANIFEST" ! -path "./$MANIFEST_SIG" \
                 | sed 's|^\./||' | LC_ALL=C sort)
        extra=$(LC_ALL=C comm -13 <(echo "$listed") <(echo "$ondisk"))
        if [ -z "$extra" ]; then PASS "(h) no unlisted files"
        else dfail manifest "(h) files not in the manifest: $(echo $extra)"; fi
    fi

    # (i) expected launch measurement
    if [ -n "$EXPECTED_MEASUREMENT" ] && [ "$meas" = "$EXPECTED_MEASUREMENT" ]; then
        PASS "(i) measurement == expected ($EXPECTED_MEASUREMENT_FILE)"
    else
        dfail expected "(i) measurement $meas != expected '${EXPECTED_MEASUREMENT:-<none>}'"
    fi

    # (j) the calibration used is this tree's own
    if [ -s "$d/calibration.txt" ] && [ -s "$CALIBRATION_FILE" ] && cmp -s "$d/calibration.txt" "$CALIBRATION_FILE"; then
        PASS "(j) calibration.txt == $(basename "$CALIBRATION_FILE")"
    else
        dfail calibration "(j) $d/calibration.txt missing or differs from $CALIBRATION_FILE"
    fi

    MEASUREMENT="$meas"
}

# ---------------------------------------------------------
# Every experiment directory
# ---------------------------------------------------------
MEASUREMENTS=""
GOOD_DIR=""
for name in $EXP_DIRS; do
    d="$OUTPUT_DIR/$name"
    echo ""
    echo "[$name]"
    if [ ! -d "$d" ]; then FAIL "missing directory $d"; continue; fi
    MEASUREMENT=""
    check_dir "$d"
    [ -n "$MEASUREMENT" ] && MEASUREMENTS="$MEASUREMENTS $MEASUREMENT"
    [ "$DIR_FAILS" -eq 0 ] && [ -z "$GOOD_DIR" ] && GOOD_DIR="$d"
done

# (e) one measurement for all experiments
echo ""
echo "[e] launch measurement identical across experiments"
UNIQUE=$(echo $MEASUREMENTS | tr ' ' '\n' | sed '/^$/d' | sort -u | wc -l)
COUNT=$(echo $MEASUREMENTS | wc -w)
if [ "$COUNT" -eq "$(echo $EXP_DIRS | wc -w)" ] && [ "$UNIQUE" -eq 1 ]; then
    PASS "(e) $COUNT directories, measurement $(echo $MEASUREMENTS | cut -d' ' -f1)"
else
    FAIL "(e) $COUNT measurements read for $(echo $EXP_DIRS | wc -w) directories, $UNIQUE distinct"
fi

# ---------------------------------------------------------
# Negative self-test: forged evidence must be rejected
# ---------------------------------------------------------
echo ""
echo "[negative] forged evidence must FAIL"
if [ -z "$GOOD_DIR" ]; then
    FAIL "negative self-test cannot run: no directory passed the checks"
else
    MAIN_FAILURES=$FAILURES

    # 1. One flipped byte inside the signed measurement.
    T1="$WORK/neg_flip"; cp -r "$GOOD_DIR" "$T1"
    b=$(od -An -tu1 -j $OFF_MEASUREMENT -N 1 "$T1/snp_report.bin" | tr -d ' ')
    printf "$(printf '\\%03o' $(( b ^ 1 )))" | dd of="$T1/snp_report.bin" bs=1 \
        seek=$OFF_MEASUREMENT conv=notrunc status=none
    if cmp -s "$GOOD_DIR/snp_report.bin" "$T1/snp_report.bin"; then
        NEG1="byte flip did not change the report"
    else
        echo "  -- running checks on the flipped-byte copy (failures expected) --"
        check_dir "$T1" 2>&1 | sed 's/^/     /'
        check_dir "$T1" >/dev/null 2>&1
        if [[ " $FAILED_CHECKS " == *" attestation "* ]]; then NEG1=""
        else NEG1="flipped report was not rejected by snpguest verify attestation (failed: ${FAILED_CHECKS:-none})"; fi
    fi

    # 2. A different public key next to the genuine report.
    T2="$WORK/neg_key"; cp -r "$GOOD_DIR" "$T2"
    openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 2>/dev/null \
        | openssl pkey -pubout -outform DER -out "$T2/snp_pubkey.der" 2>/dev/null
    if cmp -s "$GOOD_DIR/snp_pubkey.der" "$T2/snp_pubkey.der" || [ ! -s "$T2/snp_pubkey.der" ]; then
        NEG2="could not create a different public key"
    else
        echo "  -- running checks on the mismatched-key copy (failures expected) --"
        check_dir "$T2" 2>&1 | sed 's/^/     /'
        check_dir "$T2" >/dev/null 2>&1
        if [[ " $FAILED_CHECKS " == *" binding "* ]]; then NEG2=""
        else NEG2="mismatched key was not rejected by the binding check (failed: ${FAILED_CHECKS:-none})"; fi
    fi

    # 3. Genuine report and key, but run_metadata.txt records another
    #    attestation key: the report would not bind the experiment's key.
    T3="$WORK/neg_meta_key"; cp -r "$GOOD_DIR" "$T3"
    OTHER=$(openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 2>/dev/null \
        | openssl pkey -pubout -outform DER 2>/dev/null | od -An -tx1 -v | tr -d ' \n')
    if [ -z "$OTHER" ] || ! grep -q "^attestation_key_der:" "$T3/run_metadata.txt"; then
        NEG3="could not plant a different attestation_key_der"
    else
        sed -i "s/^attestation_key_der: .*/attestation_key_der: $OTHER/" "$T3/run_metadata.txt"
        if cmp -s "$GOOD_DIR/run_metadata.txt" "$T3/run_metadata.txt"; then
            NEG3="planting attestation_key_der did not change run_metadata.txt"
        else
            echo "  -- running checks on the mismatched-metadata-key copy (failures expected) --"
            check_dir "$T3" 2>&1 | sed 's/^/     /'
            check_dir "$T3" >/dev/null 2>&1
            if [[ " $FAILED_CHECKS " == *" keymeta "* ]]; then NEG3=""
            else NEG3="mismatched attestation_key_der was not rejected by check (g) (failed: ${FAILED_CHECKS:-none})"; fi
        fi
    fi

    # neg_case <name> <expected failed check> <dir>: run check_dir on a planted
    # copy and set NEG to "" if the expected check failed, else an error.
    neg_case() {
        echo "  -- running checks on the $1 copy (failures expected) --"
        check_dir "$3" 2>&1 | sed 's/^/     /'
        check_dir "$3" >/dev/null 2>&1
        if [[ " $FAILED_CHECKS " == *" $2 "* ]]; then NEG=""
        else NEG="$1 copy was not rejected by the $2 check (failed: ${FAILED_CHECKS:-none})"; fi
    }

    # 4. One changed byte in a results file.
    T4="$WORK/neg_results"; cp -r "$GOOD_DIR" "$T4"
    RF=$(cd "$T4" && ls results*.csv 2>/dev/null | head -1)
    if [ -z "$RF" ]; then
        NEG4="no results*.csv in $GOOD_DIR to tamper with"
    else
        b=$(od -An -tu1 -j 0 -N 1 "$T4/$RF" | tr -d ' ')
        printf "$(printf '\\%03o' $(( b ^ 1 )))" | dd of="$T4/$RF" bs=1 seek=0 conv=notrunc status=none
        if cmp -s "$GOOD_DIR/$RF" "$T4/$RF"; then NEG4="byte change did not alter $RF"
        else neg_case "tampered-$RF" manifest "$T4"; NEG4="$NEG"; fi
    fi

    # 5. An extra file the manifest does not list.
    T5="$WORK/neg_unlisted"; cp -r "$GOOD_DIR" "$T5"
    echo "planted,1" > "$T5/results_extra.csv"
    neg_case "unlisted-file" manifest "$T5"; NEG5="$NEG"

    # 6. Results changed and the manifest re-hashed, but not re-signed.
    T6="$WORK/neg_resigned"; cp -r "$GOOD_DIR" "$T6"
    if [ -n "$RF" ]; then
        echo "planted,1" >> "$T6/$RF"
        (cd "$T6" && grep -v "  $RF\$" "$MANIFEST" > m.tmp && sha256sum "$RF" >> m.tmp \
            && LC_ALL=C sort -k2 m.tmp > "$MANIFEST" && rm m.tmp)
        if (cd "$T6" && sha256sum -c --strict --quiet "$MANIFEST" >/dev/null 2>&1); then
            neg_case "rehashed-unsigned-manifest" mansig "$T6"; NEG6="$NEG"
        else
            NEG6="could not build a consistent re-hashed manifest"
        fi
    else
        NEG6="no results*.csv in $GOOD_DIR to tamper with"
    fi

    # 7. A different expected measurement (one flipped hex digit).
    T7="$WORK/neg_measurement"; cp -r "$GOOD_DIR" "$T7"
    SAVED_EXPECTED="$EXPECTED_MEASUREMENT"
    c=${EXPECTED_MEASUREMENT:0:1}
    [ "$c" = "0" ] && c=1 || c=0
    EXPECTED_MEASUREMENT="$c${EXPECTED_MEASUREMENT:1}"
    neg_case "wrong-expected-measurement" expected "$T7"; NEG7="$NEG"
    EXPECTED_MEASUREMENT="$SAVED_EXPECTED"

    # 8. A calibration other than the tree's own (one changed byte).
    T8="$WORK/neg_calibration"; cp -r "$GOOD_DIR" "$T8"
    SAVED_CAL="$CALIBRATION_FILE"
    CALIBRATION_FILE="$WORK/other_calibration.txt"
    { cat "$SAVED_CAL"; echo "# planted"; } > "$CALIBRATION_FILE"
    neg_case "foreign-calibration" calibration "$T8"; NEG8="$NEG"
    CALIBRATION_FILE="$SAVED_CAL"

    # 9. A signature that is not 64 bytes (DER form instead of P1363).
    T9="$WORK/neg_sigsize"; cp -r "$GOOD_DIR" "$T9"
    if p1363_to_der "$T9/$MANIFEST_SIG" "$WORK/neg9.der"; then
        cp "$WORK/neg9.der" "$T9/$MANIFEST_SIG"
        neg_case "DER-signature" mansig "$T9"; NEG9="$NEG"
    else
        NEG9="could not convert the genuine signature for the size test"
    fi

    # The intentional failures above must not count against the real run.
    FAILURES=$MAIN_FAILURES
    [ -z "$NEG1" ] && PASS "flipped byte in snp_report.bin is rejected" || FAIL "$NEG1"
    [ -z "$NEG2" ] && PASS "mismatched snp_pubkey.der is rejected" || FAIL "$NEG2"
    [ -z "$NEG3" ] && PASS "mismatched attestation_key_der in run_metadata.txt is rejected" || FAIL "$NEG3"
    [ -z "$NEG4" ] && PASS "changed byte in a results file is rejected" || FAIL "$NEG4"
    [ -z "$NEG5" ] && PASS "unlisted file in the experiment directory is rejected" || FAIL "$NEG5"
    [ -z "$NEG6" ] && PASS "re-hashed manifest without a new signature is rejected" || FAIL "$NEG6"
    [ -z "$NEG7" ] && PASS "measurement different from the expected value is rejected" || FAIL "$NEG7"
    [ -z "$NEG8" ] && PASS "calibration other than the tree's own is rejected" || FAIL "$NEG8"
    [ -z "$NEG9" ] && PASS "signature that is not 64-byte P1363 is rejected" || FAIL "$NEG9"
fi

echo ""
if [ "$FAILURES" -eq 0 ]; then
    echo "ALL PASSED"
    exit 0
else
    echo "FAIL — $FAILURES failure(s)"
    exit 1
fi
