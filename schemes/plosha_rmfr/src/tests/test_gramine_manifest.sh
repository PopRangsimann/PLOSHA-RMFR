#!/bin/bash
# T7: Gramine manifest completeness and SGX readiness check.
# Verifies every precondition the SGX run needs BEFORE running the benchmark.
# Run from the repo root or pass ROOT_DIR as $1.
set -euo pipefail

FAILURES=0
PASS() { echo "  pass: $1"; }
FAIL() { echo "  FAIL: $1" >&2; FAILURES=$((FAILURES + 1)); }

ROOT_DIR="${1:-$(cd "$(dirname "$0")/../../../.." && pwd)}"
SRC_DIR="$ROOT_DIR/schemes/plosha_rmfr/src"
TEMPLATE="$SRC_DIR/plosha_rmfr.manifest.template"
DATASET_DIR="$ROOT_DIR/dataset"
OUTPUT_DIR="$ROOT_DIR/schemes/plosha_rmfr"
MANIFEST_OUT="/tmp/plosha_rmfr_test.manifest"

echo "========================================"
echo "  T7: Gramine Manifest & SGX Readiness"
echo "  root: $ROOT_DIR"
echo "========================================"

# ---------------------------------------------------------
# [A] SGX kernel devices
# ---------------------------------------------------------
echo ""
echo "[A] SGX kernel devices"
for dev in /dev/sgx_enclave /dev/sgx_provision; do
    if [ -c "$dev" ]; then
        PASS "$dev exists and is a char device"
    else
        FAIL "$dev missing — SGX not available on this kernel"
    fi
done
# Check current user can open the enclave device
if [ -r /dev/sgx_enclave ] && [ -w /dev/sgx_enclave ]; then
    PASS "/dev/sgx_enclave is readable+writable by current user"
else
    FAIL "/dev/sgx_enclave not accessible by current user (may need sgx group)"
fi

# ---------------------------------------------------------
# [B] Gramine toolchain
# ---------------------------------------------------------
echo ""
echo "[B] Gramine toolchain"
for cmd in gramine-manifest gramine-sgx-sign gramine-sgx gramine-sgx-gen-private-key; do
    if command -v "$cmd" >/dev/null 2>&1; then
        PASS "$cmd found: $(command -v $cmd)"
    else
        FAIL "$cmd not in PATH"
    fi
done

# ---------------------------------------------------------
# [C] Enclave signing key
# ---------------------------------------------------------
echo ""
echo "[C] Enclave signing key"
KEY_PATH="$HOME/.config/gramine/enclave-key.pem"
if [ -f "$KEY_PATH" ]; then
    PASS "enclave key exists: $KEY_PATH"
    # Validate it is a real RSA-3072 private key
    if openssl rsa -in "$KEY_PATH" -check -noout 2>/dev/null; then
        PASS "enclave key passes openssl rsa -check"
    else
        FAIL "enclave key at $KEY_PATH is not a valid RSA key"
    fi
else
    FAIL "enclave key missing: $KEY_PATH  (run: gramine-sgx-gen-private-key)"
fi

# ---------------------------------------------------------
# [D] Manifest template: required fields present
# ---------------------------------------------------------
echo ""
echo "[D] Manifest template fields"
if [ ! -f "$TEMPLATE" ]; then
    FAIL "manifest template missing: $TEMPLATE"
else
    PASS "manifest template exists"
    for pattern in \
        'libos.entrypoint' \
        'sgx.enclave_size' \
        'sgx.allowed_files' \
        'dataset_dir' \
        'output_dir' \
        'path = "/dataset"' \
        'path = "/output"' \
        'uri = "file:{{ dataset_dir }}"' \
        'uri = "file:{{ output_dir }}"' \
        'loader.insecure__use_cmdline_argv'
    do
        if grep -qF "$pattern" "$TEMPLATE"; then
            PASS "template contains: $pattern"
        else
            FAIL "template MISSING: $pattern"
        fi
    done
fi

# ---------------------------------------------------------
# [E] Trusted shared libraries exist on disk
# ---------------------------------------------------------
echo ""
echo "[E] Trusted shared libraries"
for lib in \
    /usr/lib/x86_64-linux-gnu/libcrypto.so.3 \
    /usr/lib/x86_64-linux-gnu/libssl.so.3 \
    /usr/lib/x86_64-linux-gnu/libstdc++.so.6 \
    /usr/lib/x86_64-linux-gnu/libgcc_s.so.1 \
    /usr/lib/x86_64-linux-gnu/libz.so.1
do
    # Allow symlinks (most .so.X files are)
    if [ -e "$lib" ]; then
        PASS "$lib"
    else
        FAIL "$lib missing — gramine-sgx-sign will fail on trusted_files"
    fi
done

# ---------------------------------------------------------
# [F] Dataset and output directories
# ---------------------------------------------------------
echo ""
echo "[F] Dataset and output directories"
if [ -d "$DATASET_DIR" ]; then
    PASS "dataset_dir exists: $DATASET_DIR"
else
    FAIL "dataset_dir missing: $DATASET_DIR"
fi

DATASET_CSV="$DATASET_DIR/plosha_dataset.csv"
if [ -f "$DATASET_CSV" ]; then
    PASS "dataset CSV exists: $DATASET_CSV"
    # Must have at least a header + 1 data row
    LINES=$(wc -l < "$DATASET_CSV")
    if [ "$LINES" -gt 1 ]; then
        PASS "dataset CSV has $LINES lines (non-empty)"
    else
        FAIL "dataset CSV appears empty ($LINES lines)"
    fi
else
    FAIL "dataset CSV missing: $DATASET_CSV — enclave will get ENOENT at /dataset/plosha_dataset.csv"
fi

if [ -d "$OUTPUT_DIR" ]; then
    PASS "output_dir exists: $OUTPUT_DIR"
else
    FAIL "output_dir missing: $OUTPUT_DIR"
fi
# Must be writable — enclave writes results here via /output mount
if [ -w "$OUTPUT_DIR" ]; then
    PASS "output_dir is writable"
else
    FAIL "output_dir not writable: $OUTPUT_DIR"
fi

# ---------------------------------------------------------
# [G] gramine-manifest expansion produces valid TOML
# ---------------------------------------------------------
echo ""
echo "[G] gramine-manifest expansion"
cd "$SRC_DIR"
if gramine-manifest --no-check \
    -Dlog_level=error \
    -Ddataset_dir="$DATASET_DIR" \
    -Doutput_dir="$OUTPUT_DIR" \
    plosha_rmfr.manifest.template "$MANIFEST_OUT" 2>&1; then
    PASS "gramine-manifest expanded without error"
else
    FAIL "gramine-manifest failed to expand template"
fi

if [ -f "$MANIFEST_OUT" ]; then
    # Check the two critical mounts are present in the expanded manifest
    for pattern in \
        '"/dataset"' \
        '"/output"' \
        "$DATASET_DIR" \
        "$OUTPUT_DIR"
    do
        if grep -qF "$pattern" "$MANIFEST_OUT"; then
            PASS "expanded manifest contains: $pattern"
        else
            FAIL "expanded manifest MISSING: $pattern"
        fi
    done
else
    FAIL "expanded manifest file not created: $MANIFEST_OUT"
fi

# ---------------------------------------------------------
# [H] gramine-sgx-sign succeeds (dry-run against test manifest)
# ---------------------------------------------------------
echo ""
echo "[H] gramine-sgx-sign (test signing)"
BINARY="$SRC_DIR/plosha_rmfr"
if [ ! -f "$BINARY" ]; then
    FAIL "binary missing: $BINARY — run 'make' in $SRC_DIR first"
else
    PASS "binary exists: $BINARY"
    SIG_OUT="/tmp/plosha_rmfr_test.manifest.sgx"
    if gramine-sgx-sign \
        --key "$KEY_PATH" \
        --manifest "$MANIFEST_OUT" \
        --output "$SIG_OUT" 2>&1; then
        PASS "gramine-sgx-sign succeeded"
        if [ -f "$SIG_OUT" ]; then
            PASS "signed manifest created: $SIG_OUT"
        else
            FAIL "gramine-sgx-sign reported success but .manifest.sgx not created"
        fi
    else
        FAIL "gramine-sgx-sign failed — check trusted_files and key"
    fi
fi

# ---------------------------------------------------------
# Cleanup temp files
# ---------------------------------------------------------
rm -f "$MANIFEST_OUT" "${MANIFEST_OUT%.manifest}.sig" \
      "/tmp/plosha_rmfr_test.manifest.sgx" \
      "/tmp/plosha_rmfr_test.sig" 2>/dev/null || true

echo ""
echo "========================================"
if [ "$FAILURES" -eq 0 ]; then
    echo "  ALL PASSED — safe to run SGX benchmark"
    exit 0
else
    echo "  $FAILURES FAILURE(S) — fix above before running benchmark"
    exit 1
fi
