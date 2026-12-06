#!/bin/bash
# T8: Verify teeTransform() executes inside a real SGX hardware enclave.
# Builds the test binary, signs it with Gramine-SGX, runs it inside the enclave.
# Must be run from schemes/plosha_rmfr/src/tests/ or the repo root.
set -euo pipefail

FAILURES=0
PASS() { echo "  pass: $1"; }
FAIL() { echo "  FAIL: $1" >&2; FAILURES=$((FAILURES + 1)); }

TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC_DIR="$(dirname "$TESTS_DIR")"
CRYPTO_DIR="$SRC_DIR/../../../src/crypto"
KEY_PATH="$HOME/.config/gramine/enclave-key.pem"

echo "========================================"
echo "  T8: Real TEE Hardware Execution"
echo "  tests_dir: $TESTS_DIR"
echo "========================================"

cd "$TESTS_DIR"

# ---------------------------------------------------------
# [A] Build the test binary
# ---------------------------------------------------------
echo ""
echo "[A] Build test_tee_hardware"
CXX=g++
CXXFLAGS="-std=c++17 -O2 -Wall -Wextra -pthread -I$SRC_DIR"
LIBS="-lssl -lcrypto -lpthread"
SRCS="test_tee_hardware.cpp \
      $SRC_DIR/crypto_wrapper.cpp \
      $SRC_DIR/fog_node.cpp \
      $SRC_DIR/aflto.cpp \
      $SRC_DIR/rmfr.cpp \
      $SRC_DIR/ewma_predictor.cpp \
      $SRC_DIR/sensor.cpp \
      $SRC_DIR/plosha.cpp \
      $SRC_DIR/metrics.cpp \
      $CRYPTO_DIR/paillier.cpp \
      $CRYPTO_DIR/modified_ecdsa.cpp"

if $CXX $CXXFLAGS -o test_tee_hardware $SRCS $LIBS 2>&1; then
    PASS "test_tee_hardware compiled"
else
    FAIL "compilation failed"
    echo "FAIL — cannot continue"
    exit 1
fi

# ---------------------------------------------------------
# [B] Verify the binary would fail natively (self-check)
# ---------------------------------------------------------
echo ""
echo "[B] Native run must fail (no /dev/attestation outside enclave)"
if ./test_tee_hardware >/dev/null 2>&1; then
    FAIL "binary passed natively — /dev/attestation check not working"
else
    PASS "binary correctly fails outside enclave (exit code $?)"
fi

# ---------------------------------------------------------
# [C] Generate and sign the Gramine manifest
# ---------------------------------------------------------
echo ""
echo "[C] Gramine-SGX manifest and signing"
if ! command -v gramine-manifest >/dev/null 2>&1; then
    FAIL "gramine-manifest not in PATH"
    echo "FAIL — cannot continue"
    exit 1
fi

gramine-manifest --no-check \
    -Dlog_level=error \
    test_tee_hardware.manifest.template \
    test_tee_hardware.manifest 2>&1 \
    && PASS "gramine-manifest expanded" \
    || { FAIL "gramine-manifest failed"; exit 1; }

gramine-sgx-sign \
    --key "$KEY_PATH" \
    --manifest test_tee_hardware.manifest \
    --output test_tee_hardware.manifest.sgx 2>&1 \
    && PASS "gramine-sgx-sign succeeded" \
    || { FAIL "gramine-sgx-sign failed"; exit 1; }

# ---------------------------------------------------------
# [D] Run inside SGX enclave
# ---------------------------------------------------------
echo ""
echo "[D] Execute inside gramine-sgx enclave"
OUTPUT=$(gramine-sgx test_tee_hardware 2>&1)
EXIT_CODE=$?

echo "$OUTPUT"

if [ $EXIT_CODE -eq 0 ]; then
    PASS "gramine-sgx test_tee_hardware exited 0 (all assertions inside enclave passed)"
else
    FAIL "gramine-sgx test_tee_hardware exited $EXIT_CODE — TEE assertions failed inside enclave"
fi

# Double-check the output contains the expected pass lines
for expected in \
    "/dev/attestation present" \
    "my_target_info: 512 bytes" \
    "teeTransform() runs and produces correct ciphertext"
do
    if echo "$OUTPUT" | grep -q "$expected"; then
        PASS "output contains: $expected"
    else
        FAIL "output MISSING: $expected"
    fi
done

# ---------------------------------------------------------
# Cleanup
# ---------------------------------------------------------
rm -f test_tee_hardware.manifest test_tee_hardware.manifest.sgx test_tee_hardware.sig 2>/dev/null || true

echo ""
echo "========================================"
if [ "$FAILURES" -eq 0 ]; then
    echo "  ALL PASSED — teeTransform runs in real SGX hardware"
    exit 0
else
    echo "  $FAILURES FAILURE(S)"
    exit 1
fi
