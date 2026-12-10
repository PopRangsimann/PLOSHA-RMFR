#!/bin/bash
# ==========================================================================
#  PLOSHA-RMFR Benchmark Runner — AMD SEV-SNP (AWS EC2, e.g. c6a.4xlarge
#  launched with --cpu-options AmdSevSnp=enabled). Run from the repo root on
#  the Linux instance.
#
#  1. Builds PLOSHA-RMFR.
#  2. Runs every implemented experiment (kImplementedExperiments in
#     des_engine.hpp). Under MODE=snp each process runs under sudo, because
#     /dev/sev-guest is root-only, and writes snp_report.bin + snp_pubkey.der
#     into its experiment directory; the outputs are chowned back afterwards.
#  3. Runs the baselines exactly as run_benchmark.sh does, then the plots.
#  4. Runs the verification tests (run_tests.sh --snp-only under MODE=snp).
#
#  Environment:
#    MODE           snp (default) | native   native: no sudo, no attestation;
#                   results are also copied into exp*_native dirs, as
#                   run_benchmark.sh does for its native run.
#    PARALLEL_MODE  experiments (default): one process per experiment, all in
#                   parallel, each with its own log.
#                   threads: one process, --experiment all --threads $(nproc)
#                   (needs the thread-pool engine).
#    EPOCHS         epochs per run (default 30, as run_benchmark.sh)
#    EXPERIMENTS    space-separated experiment ids (default: all implemented)
#    RUN_BASELINES  1 (default) | 0   0 runs PLOSHA-RMFR and its checks only
#    SNPGUEST       snpguest binary (default: PATH, then ~/snpguest/...)
# ==========================================================================
set -euo pipefail

ROOT_DIR=$(pwd)
DATASET_PATH="$ROOT_DIR/dataset/plosha_dataset.csv"
OUT="$ROOT_DIR/schemes/plosha_rmfr"
SRC="$OUT/src"
LOG_DIR="$ROOT_DIR/logs/$(date -u +%Y-%m-%dT%H%M%SZ)"

MODE="${MODE:-snp}"
PARALLEL_MODE="${PARALLEL_MODE:-experiments}"
EPOCHS="${EPOCHS:-30}"
RUN_BASELINES="${RUN_BASELINES:-1}"

case "$MODE" in snp|native) ;; *) echo "ERROR: MODE must be snp or native" >&2; exit 1;; esac
case "$PARALLEL_MODE" in experiments|threads) ;; *)
  echo "ERROR: PARALLEL_MODE must be experiments or threads" >&2; exit 1;; esac

if [ -z "${EXPERIMENTS:-}" ]; then
  EXPERIMENTS=$(grep -o 'kImplementedExperiments\[\] *= *{[^}]*}' "$SRC/des_engine.hpp" \
                | sed 's/.*{\(.*\)}/\1/' | tr ',' ' ')
fi
EXPERIMENTS=$(echo $EXPERIMENTS)
[ -n "$EXPERIMENTS" ] || { echo "ERROR: no experiments found" >&2; exit 1; }

mkdir -p "$LOG_DIR"
echo "=========================================="
echo "  PLOSHA-RMFR Benchmark Runner (SEV-SNP)"
echo "  mode=$MODE parallel=$PARALLEL_MODE epochs=$EPOCHS"
echo "  experiments: $EXPERIMENTS"
echo "  logs: $LOG_DIR"
echo "=========================================="

# ---------------------------------------------------------
# Preflight: under MODE=snp a missing device or tool is fatal
# ---------------------------------------------------------
RUN_AS=()
if [ "$MODE" = "snp" ]; then
  [ -e /dev/sev-guest ] || { echo "ERROR: /dev/sev-guest not found: not an SEV-SNP guest" >&2; exit 1; }
  if [ -z "${SNPGUEST:-}" ]; then
    SNPGUEST="$(command -v snpguest || true)"
    [ -z "$SNPGUEST" ] && [ -x "$HOME/snpguest/target/release/snpguest" ] && \
      SNPGUEST="$HOME/snpguest/target/release/snpguest"
  fi
  [ -n "${SNPGUEST:-}" ] && [ -x "$SNPGUEST" ] || { echo "ERROR: snpguest not found (set SNPGUEST)" >&2; exit 1; }
  export SNPGUEST
  sudo -n true 2>/dev/null || { echo "ERROR: MODE=snp needs passwordless sudo" >&2; exit 1; }
  RUN_AS=(sudo -n)
  dmesg_line=$(sudo -n dmesg | grep -m1 "SEV: Status" || true)
  echo "  guest: ${dmesg_line:-<no SEV status line in dmesg>}"
fi

# ---------------------------------------------------------
# 1. Build
# ---------------------------------------------------------
echo "[1/4] PLOSHA-RMFR build..."
cd "$SRC"
make clean && make
cd "$ROOT_DIR"

# ---------------------------------------------------------
# 2. PLOSHA-RMFR experiments
# ---------------------------------------------------------
echo "[2/4] PLOSHA-RMFR experiments ($PARALLEL_MODE)..."
START=$(date +%s)
declare -A PIDS=()
if [ "$PARALLEL_MODE" = "experiments" ]; then
  for e in $EXPERIMENTS; do
    "${RUN_AS[@]}" "$SRC/plosha_rmfr" --experiment "$e" --epochs "$EPOCHS" \
      --dataset "$DATASET_PATH" --output "$OUT" > "$LOG_DIR/exp$e.log" 2>&1 &
    PIDS[$e]=$!
    echo "  exp$e -> pid ${PIDS[$e]}, log $LOG_DIR/exp$e.log"
  done
else
  "${RUN_AS[@]}" "$SRC/plosha_rmfr" --experiment all --threads "$(nproc)" \
    --epochs "$EPOCHS" --dataset "$DATASET_PATH" --output "$OUT" \
    > "$LOG_DIR/all.log" 2>&1 &
  PIDS[all]=$!
  echo "  all -> pid ${PIDS[all]}, log $LOG_DIR/all.log"
fi

FAILED_RUNS=""
for k in "${!PIDS[@]}"; do
  if wait "${PIDS[$k]}"; then
    echo "  ✔ $k finished"
  else
    echo "  ✘ $k exited with status $? (see log)" >&2
    FAILED_RUNS="$FAILED_RUNS $k"
  fi
done
echo "  wall time: $(( $(date +%s) - START )) s"

if [ "$MODE" = "snp" ]; then
  # Host-provided VLEK for the verification test; the ARK/ASVK chain is fetched
  # fresh from AMD KDS by the test itself.
  sudo -n mkdir -p "$OUT/snp_certs"
  sudo -n "$SNPGUEST" certificates pem "$OUT/snp_certs"
  sudo -n chown -R "$(id -u):$(id -g)" "$OUT" "$LOG_DIR"
fi

[ -z "$FAILED_RUNS" ] || { echo "ERROR: failed runs:$FAILED_RUNS" >&2; exit 1; }

if [ "$MODE" = "native" ]; then
  for d in "$OUT"/exp*_*/; do
    d=$(basename "$d")
    case "$d" in *_native) continue;; esac
    mkdir -p "$OUT/${d}_native"
    cp -r "$OUT/$d/"* "$OUT/${d}_native/"
  done
fi

# ---------------------------------------------------------
# 3. Baselines and plots (same as run_benchmark.sh)
# ---------------------------------------------------------
if [ "$RUN_BASELINES" = "1" ]; then
echo "[3/4] Baselines..."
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
# Plots
# ---------------------------------------------------------
cd "$ROOT_DIR/plots"
python3 generate_plots.py
cd "$ROOT_DIR"
else
  echo "[3/4] Baselines skipped (RUN_BASELINES=0)"
fi

# ---------------------------------------------------------
# 4. Verification
# ---------------------------------------------------------
echo "[4/4] Verification..."
TESTS_DIR="$SRC/tests"
if [ "$MODE" = "snp" ]; then
  EXP_DIRS=""
  # One directory per experiment: exp<N>_<name>, excluding the _native copies.
  # A missing directory is caught by the tests, never skipped.
  for e in $EXPERIMENTS; do
    d=$(cd "$OUT" && ls -d exp${e}_* 2>/dev/null | grep -v '_native$' | head -1 || true)
    EXP_DIRS="$EXP_DIRS ${d:-exp${e}_MISSING}"
  done
  export EXP_DIRS
  bash "$TESTS_DIR/run_tests.sh" --snp-only
else
  bash "$TESTS_DIR/test_sgx_provenance.sh" native "$OUT"
fi
echo "=========================================="
echo "  Benchmark complete. All checks passed."
echo "=========================================="
