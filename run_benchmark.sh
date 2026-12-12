#!/bin/bash
set -euo pipefail

ROOT_DIR=$(pwd)
DATASET_PATH="$ROOT_DIR/dataset/plosha_dataset.csv"
SGX_OUTPUT="$ROOT_DIR/schemes/plosha_rmfr"

echo "=========================================="
echo "    PLOSHA-RMFR Benchmark Runner"
echo "=========================================="

# ---------------------------------------------------------
# 1a. PLOSHA-RMFR — Native (baseline comparison reference)
# ---------------------------------------------------------
echo "[1/6] PLOSHA-RMFR native build..."
cd "$ROOT_DIR/schemes/plosha_rmfr/src"
make clean && make
# Calibration is fixed before evaluation (tex 3874-3878) and is per platform:
# the runs hard-check that the cost model matches the CPU they spend.
# Calibrate and run with the same --threads (default: all logical cores),
# one plosha_rmfr process at a time.
./plosha_rmfr --calibrate "$SGX_OUTPUT/calibration_native.txt"
./plosha_rmfr --experiment all --epochs 30 --dataset "$DATASET_PATH" \
              --calibration "$SGX_OUTPUT/calibration_native.txt" \
              --output "$SGX_OUTPUT"
echo "✔ Native run complete."

# Back up native results before SGX overwrites them
PLOSHA_EXP_DIRS="exp1_ablation exp2_scheduling exp3_recovery exp4_granularity exp5_communication exp6_completeness"
for d in $PLOSHA_EXP_DIRS; do
  if [ -d "$SGX_OUTPUT/$d" ]; then
    mkdir -p "$SGX_OUTPUT/${d}_native"
    cp -r "$SGX_OUTPUT/$d/"* "$SGX_OUTPUT/${d}_native/"
  fi
done

# ---------------------------------------------------------
# 1b. PLOSHA-RMFR — Intel SGX (real hardware, paper claim)
# ---------------------------------------------------------
echo "[2/6] PLOSHA-RMFR SGX build and run..."

gramine-manifest --no-check -Dlog_level=error \
  -Ddataset_dir="$ROOT_DIR/dataset" \
  -Doutput_dir="$SGX_OUTPUT" \
  plosha_rmfr.manifest.template plosha_rmfr.manifest

if [ ! -f "$HOME/.config/gramine/enclave-key.pem" ]; then
  gramine-sgx-gen-private-key
fi

gramine-sgx-sign --manifest plosha_rmfr.manifest \
                 --output plosha_rmfr.manifest.sgx

for d in $PLOSHA_EXP_DIRS; do
  mkdir -p "$SGX_OUTPUT/$d"
done

gramine-sgx plosha_rmfr --calibrate /output/calibration_sgx.txt
gramine-sgx plosha_rmfr --experiment all --epochs 30 \
  --dataset /dataset/plosha_dataset.csv --calibration /output/calibration_sgx.txt --output /output

echo "✔ SGX run complete."

# Verify every PLOSHA experiment was written by the enclave run.
for d in $PLOSHA_EXP_DIRS; do
  METADATA="$SGX_OUTPUT/$d/run_metadata.txt"
  if [ ! -f "$METADATA" ]; then
    echo "ERROR: $METADATA not found — SGX run may have failed." >&2
    exit 1
  fi
  MODE=$(grep "^execution_mode:" "$METADATA" | cut -d' ' -f2)
  if [ "$MODE" != "gramine-sgx" ]; then
    echo "ERROR: $d execution_mode='$MODE', expected 'gramine-sgx'." >&2
    exit 1
  fi
done
echo "✔ Verified: execution_mode=gramine-sgx for $PLOSHA_EXP_DIRS"

# ---------------------------------------------------------
# 2. Fault-Tolerant Workflow — Ref[37]
# ---------------------------------------------------------
echo "[3/6] Fault-Tolerant Workflow (Ref[37])..."
cd "$ROOT_DIR/schemes/fault_tolerant_workflow/src"
make clean && make
./ftworkflow --experiment all --dataset "$DATASET_PATH"
echo "✔ FT-Workflow complete."

# ---------------------------------------------------------
# 3. Robust IIoT — Ref[24]
# ---------------------------------------------------------
echo "[4/6] Robust IIoT (Ref[24])..."
cd "$ROOT_DIR/schemes/robust_iiot/src"
make clean && make
mkdir -p ../exp4_loss_exposure
./exp5_loss_exposure
echo "✔ Robust IIoT complete."

# ---------------------------------------------------------
# 4. FedDQN — Ref[22]
# ---------------------------------------------------------
echo "[5/6] FedDQN (Ref[22])..."
cd "$ROOT_DIR/schemes/fed_dqn/src"
make clean && make
mkdir -p ../exp3_failure_rate ../exp2_scheduling_efficiency
./exp4_failure_rate
./exp9_scheduling_efficiency
echo "✔ FedDQN complete."

# ---------------------------------------------------------
# 5. FT-Serverless Edge — Ref[38], 10 seeds per point
# ---------------------------------------------------------
echo "[6/6] FT-Serverless Edge (Ref[38])..."
cd "$ROOT_DIR/schemes/ft_serverless_edge/src"
make clean && make

NUM_SEEDS=30
BASE_SEED=12345

run_avg() {
  local exp=$1 var=$2; shift 2
  local sum1=0 sum2=0 sum3=0
  for s in $(seq $BASE_SEED $((BASE_SEED + NUM_SEEDS - 1))); do
    local line m1 m2 m3
    line=$(./ft_serverless_sim --experiment "$exp" --variable "$var" \
             --seed "$s" "$@" --dataset "$DATASET_PATH")
    m1=$(echo "$line" | awk -F',' '{print $2}')
    m2=$(echo "$line" | awk -F',' '{print $3}')
    m3=$(echo "$line" | awk -F',' '{print $4}')
    sum1=$(echo "$sum1 + ${m1:-0}" | bc -l)
    sum2=$(echo "$sum2 + ${m2:-0}" | bc -l)
    sum3=$(echo "$sum3 + ${m3:-0}" | bc -l)
  done
  printf "%s,%.6f,%.6f,%.6f\n" "$var" \
    "$(echo "$sum1 / $NUM_SEEDS" | bc -l)" \
    "$(echo "$sum2 / $NUM_SEEDS" | bc -l)" \
    "$(echo "$sum3 / $NUM_SEEDS" | bc -l)"
}

mkdir -p ../exp3_failure_rate ../exp4_loss_exposure \
         ../exp5_recovery_comm ../exp2_scheduling_efficiency

echo "variable_value,primary_metric,secondary_metric_1,secondary_metric_2" \
  > ../exp3_failure_rate/results.csv
for v in 0.02 0.04 0.06 0.08 0.10 0.12 0.14 0.16 0.18 0.20 0.25 0.30 0.35; do
  run_avg 4 "$v" >> ../exp3_failure_rate/results.csv
done

echo "variable_value,primary_metric,secondary_metric_1,secondary_metric_2" \
  > ../exp4_loss_exposure/results.csv
for v in 1 2 3 4 5 6 7 8 9 10 12 14 16 18 20; do
  run_avg 5 "$v" >> ../exp4_loss_exposure/results.csv
done

echo "variable_value,primary_metric,secondary_metric_1,secondary_metric_2" \
  > ../exp5_recovery_comm/results.csv
for v in 1 2 3 4 5 6 7 8 9 10; do
  run_avg 6 "$v" >> ../exp5_recovery_comm/results.csv
done

echo "num_fog_nodes,scheduling_latency_ms,workload_imbalance" \
  > ../exp2_scheduling_efficiency/results.csv
for v in 5 10 15 20 25 30 35 40 45 50; do
  line=$(./ft_serverless_sim --experiment 9 --variable "$v" \
           --cloudlets "$v" --sensors 12600 --seed "$BASE_SEED" \
           --dataset "$DATASET_PATH")
  sched_lat=$(echo "$line" | awk -F',' '{print $2}')
  imbalance=$(echo "$line"  | awk -F',' '{print $3}')
  printf "%s,%.6f,%.6f\n" "$v" "${sched_lat:-0}" "${imbalance:-0}" \
    >> ../exp2_scheduling_efficiency/results.csv
done
echo "✔ FT-Serverless Edge complete."

# ---------------------------------------------------------
# Plots
# ---------------------------------------------------------
cd "$ROOT_DIR/plots"
python3 generate_plots.py

# ---------------------------------------------------------
# Auto-check: verify SGX provenance and TEE hardware
# ---------------------------------------------------------
echo ""
echo "=========================================="
echo "    Post-run verification"
echo "=========================================="
TESTS_DIR="$ROOT_DIR/schemes/plosha_rmfr/src/tests"

# run_tests.sh --sgx-only runs T1+T6+T8 and writes a timestamped evidence log
# to schemes/plosha_rmfr/test_evidence/TIMESTAMP.log
if bash "$TESTS_DIR/run_tests.sh" --sgx-only; then
    echo ""
    echo "=========================================="
    echo "    Benchmark complete. All checks passed."
    EVIDENCE=$(ls -t "$ROOT_DIR/schemes/plosha_rmfr/test_evidence/"*.log 2>/dev/null | head -1)
    [ -n "$EVIDENCE" ] && echo "    Evidence : $EVIDENCE"
    echo "=========================================="
else
    echo ""
    echo "=========================================="
    echo "    Benchmark complete. CHECK(S) FAILED."
    echo "    Results must not be used for submission."
    echo "    See: $ROOT_DIR/schemes/plosha_rmfr/test_evidence/"
    echo "=========================================="
    exit 1
fi
