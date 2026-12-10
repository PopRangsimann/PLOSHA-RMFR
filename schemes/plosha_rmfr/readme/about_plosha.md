# How to Run PLOSHA-RMFR Experiments

This document explains how to compile and run the PLOSHA-RMFR Discrete-Event Simulation (DES) benchmark. 

All commands must be executed from within the `src/` directory.

## 1. Bare-Metal Execution (Fastest for debugging)
Use this to quickly test the code logic without the Intel SGX/Gramine LibOS overhead.

```bash
cd /run/media/peppo/DATA1/PLOSHA/PLOSHA-RMFR(cpp)/schemes/plosha_rmfr/src
make clean && make

# Quick check of one experiment (reduced sweep, 2 runs, 3 epochs)
./plosha_rmfr --experiment 1 --smoke --runs 2 --epochs 3 \
  --dataset ../../../dataset/plosha_dataset.csv --output ../

# Run Experiments 1-6 as configured in the paper (30 runs x 30 epochs)
./plosha_rmfr --experiment all \
  --dataset ../../../dataset/plosha_dataset.csv --output ../
```

## 2. Gramine TEE Execution (For Paper Results)
Use this to run the simulation inside the **Intel SGX Enclave** using Gramine. This is the execution mode that validates the TEE claims in the paper. The Paillier pre-computation pool ensures that the enclave does not freeze during random number generation.

```bash
cd /run/media/peppo/DATA1/PLOSHA/PLOSHA-RMFR(cpp)/schemes/plosha_rmfr/src
make clean && make

# 1. Build the Gramine Manifest right here in the src/ directory
# This generates the correct security hash for the new binary and maps the folders
gramine-manifest --no-check \
  -Dlog_level=error \
  -Ddataset_dir="/run/media/peppo/DATA1/PLOSHA/PLOSHA-RMFR(cpp)/dataset" \
  -Doutput_dir="/run/media/peppo/DATA1/PLOSHA/PLOSHA-RMFR(cpp)/schemes/plosha_rmfr" \
  plosha_rmfr.manifest.template plosha_rmfr.manifest

# 2. Run the enclave (Single experiment, quick test)
gramine-direct ./plosha_rmfr --experiment 1 --smoke --runs 2 --epochs 3 \
  --dataset /dataset/plosha_dataset.csv --output /output

# 3. Run the enclave (Experiments 1-6, 30 runs x 30 epochs)
gramine-direct ./plosha_rmfr --experiment all \
  --dataset /dataset/plosha_dataset.csv --output /output
```

## Where do the results go?
The simulation automatically routes the output to the correct experiment folder (`exp1_ablation`, `exp2_scheduling`, `exp3_recovery`, `exp4_granularity`, `exp5_communication`, `exp6_completeness`, each with results*.csv, epoch_records.csv, audit.csv and run_metadata.txt) provided the `--output` argument points to the root of the `plosha_rmfr` directory (which is mapped to `/output` inside Gramine).

## Options
`--experiment 1-6|all`, `--variant NAME` (only sweep points of one variant), `--runs N` (default 30), `--epochs N` (default 30), `--threads N` (default: all cores), `--smoke` (reduced sweeps), `--dataset PATH`, `--output DIR`, `--calibration FILE`, `--calibrate FILE`.

### Calibration and the simulated clock

Every cryptographic operation runs for real, but the simulated clock is charged from a calibrated cost model (per-primitive CPU cost, measured once per platform), not from the live CPU time of each call. A run is therefore reproducible from its seed and the calibration file: the same seed gives bit-identical results on any thread count. Measure the calibration once on the platform that runs the experiments, then pass it to every experiment:

```bash
./plosha_rmfr --calibrate ../calibration.txt
./plosha_rmfr --experiment all --calibration ../calibration.txt --output ..
```

The file also holds the Phase III coefficients beta_p, beta_c, beta_s and beta_rec, derived from the cost model on a development trace (tex 3874-3878). Without `--calibration` the program measures one at startup and records that in run_metadata.txt. Each run hard-checks that the modeled CPU is between 0.5x and 1.25x of the CPU it actually spent, so a calibration from another machine is refused.

Every run is checked inside the binary (E_sum = 0, coverage invariants, activation bound, thresholds in T, failure schedule applied); a violation aborts the experiment. Tests: `cd src/tests && bash run_tests.sh --no-sgx`.
