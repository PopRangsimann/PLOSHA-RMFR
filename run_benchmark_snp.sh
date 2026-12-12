#!/bin/bash
# ==========================================================================
#  PLOSHA-RMFR Benchmark Runner — AMD SEV-SNP (AWS EC2, e.g. c6a.4xlarge
#  launched with --cpu-options AmdSevSnp=enabled). Run from the repo root on
#  the Linux instance.
#
#  1. Builds PLOSHA-RMFR and measures this machine's calibration
#     (plosha_rmfr --calibrate <out>/calibration_<MODE>.txt).
#  2. Runs the selected paper experiments (Exp1-6). Under MODE=snp each
#     process runs under sudo, because /dev/sev-guest is root-only, and writes
#     snp_report.bin + snp_pubkey.der into its experiment directory; the
#     outputs are chowned back afterwards.
#  3. Runs the baselines exactly as run_benchmark.sh does, then the plots.
#  4. Runs the verification tests (run_tests.sh --snp-only under MODE=snp).
#
#  Usage: run_benchmark_snp.sh [options]   (options are passed to plosha_rmfr)
#    --experiment <1-6|all>  experiment to run; repeat or comma-separate for
#                            several (e.g. --experiment 1,3). Default: all
#    --threads <N>           worker threads per plosha_rmfr process (default:
#                            physical cores / concurrent processes). Busy
#                            threads may not exceed the physical cores: two
#                            busy SMT siblings make each primitive cost about
#                            twice the calibrated CPU, and plosha_rmfr's cost
#                            model hard check then fails the run.
#    --variant <NAME>        run only sweep points of this variant
#    --runs <N>              independent runs per sweep point
#    --epochs <N>            epochs per run
#    --smoke                 reduced sweeps (quick check of the pipeline)
#
#  Environment:
#    MODE           snp (default) | native   native: no sudo, no attestation;
#                   results are also copied into exp*_native dirs, as
#                   run_benchmark.sh does for its native run.
#    PARALLEL_MODE  experiments (default): one process per experiment, all in
#                   parallel, each with its own log and cores/N threads.
#                   threads: one process at a time with all physical cores (a single
#                   --experiment all process when all six are selected).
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
RUN_BASELINES="${RUN_BASELINES:-1}"

case "$MODE" in snp|native) ;; *) echo "ERROR: MODE must be snp or native" >&2; exit 1;; esac
case "$PARALLEL_MODE" in experiments|threads) ;; *)
  echo "ERROR: PARALLEL_MODE must be experiments or threads" >&2; exit 1;; esac
# The old EPOCHS / EXPERIMENTS variables are gone; refuse them rather than
# silently running a different configuration.
[ -z "${EPOCHS:-}" ] || { echo "ERROR: EPOCHS is no longer read; use --epochs (see --help)" >&2; exit 1; }
[ -z "${EXPERIMENTS:-}" ] || { echo "ERROR: EXPERIMENTS is no longer read; use --experiment (see --help)" >&2; exit 1; }

# Paper experiment -> output directory (experimentDir() in experiments.cpp;
# same names as PLOSHA_EXP_DIRS in run_benchmark.sh).
exp_dir() {
  case "$1" in
    1) echo exp1_ablation ;;      2) echo exp2_scheduling ;;
    3) echo exp3_recovery ;;      4) echo exp4_granularity ;;
    5) echo exp5_communication ;; 6) echo exp6_completeness ;;
    *) return 1 ;;
  esac
}

EXPERIMENTS=""
THREADS=""
PASS_ARGS=()   # options forwarded unchanged to every plosha_rmfr process
while [ $# -gt 0 ]; do
  case "$1" in
    -h|--help) sed -n '2,36p' "$0"; exit 0 ;;
    --experiment)
      [ $# -ge 2 ] || { echo "ERROR: --experiment needs a value" >&2; exit 1; }
      for e in ${2//,/ }; do
        if [ "$e" = "all" ]; then EXPERIMENTS="$EXPERIMENTS 1 2 3 4 5 6"
        elif exp_dir "$e" >/dev/null; then EXPERIMENTS="$EXPERIMENTS $e"
        else echo "ERROR: --experiment must be 1-6 or all (got '$e')" >&2; exit 1; fi
      done
      shift 2 ;;
    --threads|--runs|--epochs)
      [ $# -ge 2 ] && [[ "$2" =~ ^[1-9][0-9]*$ ]] || { echo "ERROR: $1 needs a positive integer" >&2; exit 1; }
      if [ "$1" = "--threads" ]; then THREADS="$2"; else PASS_ARGS+=("$1" "$2"); fi
      shift 2 ;;
    --variant)
      [ $# -ge 2 ] && [ -n "$2" ] || { echo "ERROR: --variant needs a value" >&2; exit 1; }
      PASS_ARGS+=("$1" "$2"); shift 2 ;;
    --smoke) PASS_ARGS+=("$1"); shift ;;
    *) echo "ERROR: unknown argument '$1' (see --help)" >&2; exit 1 ;;
  esac
done
# Default all six; de-duplicate and sort the selection.
EXPERIMENTS=$(echo ${EXPERIMENTS:-1 2 3 4 5 6} | tr ' ' '\n' | sort -nu | tr '\n' ' ')
EXPERIMENTS=$(echo $EXPERIMENTS)
N_EXP=$(echo $EXPERIMENTS | wc -w)

PLOSHA_EXP_DIRS=""
for e in $EXPERIMENTS; do PLOSHA_EXP_DIRS="$PLOSHA_EXP_DIRS $(exp_dir "$e")"; done
PLOSHA_EXP_DIRS=$(echo $PLOSHA_EXP_DIRS)
export PLOSHA_EXP_DIRS

# Physical cores (unique core,socket pairs); SMT siblings do not count.
CORES=$(lscpu -p=Core,Socket 2>/dev/null | grep -v '^#' | sort -u | wc -l)
[ "$CORES" -ge 1 ] || CORES=$(nproc)
if [ "$PARALLEL_MODE" = "experiments" ]; then CONCURRENT=$N_EXP; else CONCURRENT=1; fi
if [ -z "$THREADS" ]; then
  THREADS=$(( CORES / CONCURRENT )); [ "$THREADS" -ge 1 ] || THREADS=1
fi
if [ $(( THREADS * CONCURRENT )) -gt "$CORES" ]; then
  echo "ERROR: $CONCURRENT process(es) x --threads $THREADS exceeds $CORES physical cores;" \
       "the calibrated cost model would not hold (use fewer threads or PARALLEL_MODE=threads)" >&2
  exit 1
fi

mkdir -p "$LOG_DIR"
echo "=========================================="
echo "  PLOSHA-RMFR Benchmark Runner (SEV-SNP)"
echo "  mode=$MODE parallel=$PARALLEL_MODE threads/process=$THREADS physical_cores=$CORES"
echo "  experiments: $EXPERIMENTS ($PLOSHA_EXP_DIRS)"
echo "  plosha_rmfr options: ${PASS_ARGS[*]:-<defaults>}"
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

# Stale outputs of a previous run must not pass for this one's.
for d in $PLOSHA_EXP_DIRS; do
  "${RUN_AS[@]}" rm -rf "$OUT/$d"
done

# Calibration is fixed before evaluation and is per platform (as in
# run_benchmark.sh): measured here, on this machine (the SNP guest under
# MODE=snp, the native twin under MODE=native), never copied from another
# one. Every experiment gets --calibration and stores a byte copy of it in its
# signed results manifest. --calibrate measures with LOAD_THREADS busy
# threads, the same total load as the experiment processes below
# (CONCURRENT processes x THREADS each), and the file must record it.
CALIBRATION="$OUT/calibration_$MODE.txt"
LOAD_THREADS=$(( THREADS * CONCURRENT ))
"${RUN_AS[@]}" rm -f "$CALIBRATION"
echo "  calibrating on $(hostname) with $LOAD_THREADS concurrent thread(s) -> $CALIBRATION"
"${RUN_AS[@]}" "$SRC/plosha_rmfr" --calibrate "$CALIBRATION" --threads "$LOAD_THREADS" > "$LOG_DIR/calibrate.log" 2>&1 \
  || { echo "ERROR: calibration failed (see $LOG_DIR/calibrate.log)" >&2; exit 1; }
"${RUN_AS[@]}" test -s "$CALIBRATION" || { echo "ERROR: $CALIBRATION not written" >&2; exit 1; }
CAL_LOAD=$("${RUN_AS[@]}" awk '$1 == "load_threads" {print $2}' "$CALIBRATION")
[ "$CAL_LOAD" = "$LOAD_THREADS" ] || {
  echo "ERROR: calibration load_threads '$CAL_LOAD' != run load $LOAD_THREADS" >&2; exit 1; }

# ---------------------------------------------------------
# 2. PLOSHA-RMFR experiments
# ---------------------------------------------------------
echo "[2/4] PLOSHA-RMFR experiments ($PARALLEL_MODE)..."
START=$(date +%s)
plosha() {  # plosha <experiment arg> <log name>
  "${RUN_AS[@]}" "$SRC/plosha_rmfr" --experiment "$1" --threads "$THREADS" \
    ${PASS_ARGS[@]+"${PASS_ARGS[@]}"} --calibration "$CALIBRATION" \
    --dataset "$DATASET_PATH" --output "$OUT" > "$LOG_DIR/$2.log" 2>&1
}
FAILED_RUNS=""
if [ "$PARALLEL_MODE" = "experiments" ]; then
  declare -A PIDS=()
  for e in $EXPERIMENTS; do
    plosha "$e" "exp$e" &
    PIDS[$e]=$!
    echo "  exp$e -> pid ${PIDS[$e]}, log $LOG_DIR/exp$e.log"
  done
  for k in "${!PIDS[@]}"; do
    if wait "${PIDS[$k]}"; then
      echo "  ✔ exp$k finished"
    else
      echo "  ✘ exp$k exited with status $? (see log)" >&2
      FAILED_RUNS="$FAILED_RUNS exp$k"
    fi
  done
else
  if [ "$N_EXP" -eq 6 ]; then RUNS_LIST="all"; else RUNS_LIST="$EXPERIMENTS"; fi
  for e in $RUNS_LIST; do
    echo "  exp$e (log $LOG_DIR/exp$e.log)"
    if plosha "$e" "exp$e"; then echo "  ✔ exp$e finished"
    else echo "  ✘ exp$e exited with status $? (see log)" >&2; FAILED_RUNS="$FAILED_RUNS exp$e"; fi
  done
fi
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
  for d in $PLOSHA_EXP_DIRS; do
    rm -rf "$OUT/${d}_native"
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
cd "$ROOT_DIR"
else
  echo "[3/4] Baselines skipped (RUN_BASELINES=0)"
fi

# ---------------------------------------------------------
# 4. Verification
# ---------------------------------------------------------
echo "[4/4] Verification ($PLOSHA_EXP_DIRS)..."
TESTS_DIR="$SRC/tests"
# PLOSHA_EXP_DIRS (exported above) limits the checks to the experiments of
# this run; a missing directory is a failure, never a skip.
if [ "$MODE" = "snp" ]; then
  bash "$TESTS_DIR/run_tests.sh" --snp-only
else
  bash "$TESTS_DIR/test_sgx_provenance.sh" native "$OUT"
fi
echo "=========================================="
echo "  Benchmark complete. All checks passed."
echo "=========================================="
