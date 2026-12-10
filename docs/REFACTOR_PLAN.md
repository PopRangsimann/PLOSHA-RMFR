# PLOSHA-RMFR Refactor Plan

**Source of truth**: `References/PLOSHA-RMFR.tex` (current paper, latest version)  
**Goal**: Make every experiment in the code match the paper exactly.  
**No deadline.**

---

## Decisions made

| # | Decision |
|---|----------|
| 1 | E_sum (Exp6) — expose Paillier secret key inside DES simulator to compute decryption error |
| 2 | Empirical Oracle (Exp4) — 16× runtime cost accepted |
| 3 | External baseline CSV format — defined in `docs/BASELINE_FORMAT.md` |
| 4 | All figures must be 4-panel PDFs: `figures/Exp1.pdf` … `figures/Exp6.pdf` |
| 5 | Match current paper exactly; ask if impossible |

---

## Status

| Exp | Description | Status |
|-----|-------------|--------|
| Exp1 | Ablation of PLOSHA Aggregation Architecture | **PARTIAL** — see issues below |
| Exp2 | Predictive Scheduling and Workload Distribution | **PARTIAL** — missing Reactive/NoRisk variants |
| Exp3 | Fault-Recovery Efficiency and Node-Outage Resilience | **WRONG** — wrong sensor/fog count, missing Scenario B |
| Exp4 | Cost-Aware Adaptive Aggregation Granularity | **WRONG** — completely different experiment |
| Exp5 | Communication and Durable Checkpointing Overhead | **WRONG** — wrong x-axis |
| Exp6 | Aggregation Completeness, Correctness, and Availability | **WRONG** — different purpose |

---

## Exp1 — Ablation of PLOSHA Aggregation Architecture

### Paper spec (PLOSHA-RMFR.tex lines 3910–3984)
- 5 variants: Flat-Epoch, Fixed-Slot, Adaptive-Slot, Fixed-DMC, Full PLOSHA
- Fixed m=8; adaptive m*∈[1,16]
- **Sensor sweep 500–10,000, failure-free (failure_rate=0.0)**
- **Additional Scenario B**: 1,000 sensors, 10 fog nodes, one node failing at 25%/50%/75% of epoch
- Measures: aggregation latency, CPU time, G_reuse=N_cp/N_due, reconstruction workload
- 4-panel figure `figures/Exp1.pdf`

### Code issues
1. `EXP1_ABLATION_FAILURE_RATE = 0.50` → must be `0.0`
2. Scenario B not implemented
3. `N_due` not stored in `EpochMetrics` → G_reuse formula can't be computed
4. `generate_plots.py` only produces 1 panel

### Changes needed
- `src/config.hpp`: `EXP1_ABLATION_FAILURE_RATE = 0.0`
- `src/metrics.hpp`: add `int n_due = 0` to `EpochMetrics`
- `src/des_engine.cpp`: set `N_due` when failure occurs; add Scenario B loop (fixed 1000 sensors, 10 fog, cycle injection_time 0.25/0.50/0.75)
- `src/metrics.cpp`: add `n_due` to `commitRun` averaging and `writeAblationResultsFile`
- `plots/generate_plots.py`: 4-panel figure

---

## Exp2 — Predictive Scheduling and Workload Distribution

### Paper spec (lines 3987–4073)
- Fog nodes 5–100, 100 sensors/node, 5:1 capacity ratio
- 30 epochs, burst×1.5 at epoch 12, 20% node degradation at epoch 21
- **Internal variants**: Reactive (no EWMA), NoRisk (no reliability term)
- External baselines: ref22, ref37, ref38
- Measures: I_W (capacity-normalized), scheduling latency, queue occupancy, migration frequency, deadline-miss ratio
- 4-panel figure `figures/Exp2.pdf`: (a) workload imbalance, (b) scheduling latency, (c) runtime imbalance trajectory, (d) deadline-miss ratio

### Code issues
1. Reactive and NoRisk variants not implemented
2. Only 1-panel figure generated
3. Capacity-normalized I_W formula: verify `u_j = w_j/c_j` is used (not raw workload)

### Changes needed
- `src/des_engine.cpp`: add Reactive and NoRisk as separate sweep runs in `runExp2_SchedulingEfficiency`
- `src/config.hpp`: add `bool reactive_scheduling` and `bool no_risk_scheduling` flags
- `plots/generate_plots.py`: 4-panel figure

---

## Exp3 — Fault-Recovery Efficiency and Node-Outage Resilience

### Paper spec (lines 4076–4168)
- **Scenario A**: 5,000 sensors, 50 fog nodes, failure rate 2–20% (1–10 nodes), failure at midpoint
- **Scenario B**: 1,000 sensors, 10 fog nodes, 1 node fails at 25%/50%/75% of epoch, retransmission enabled AND disabled
- Compares: RMFR-NoDMC, Fixed-DMC, Full RMFR, ref24, ref37, ref38
- Measures: failure-detection latency, ownership-transfer latency, key-provisioning latency, checkpoint-restore time, reconstruction time, end-to-end recovery latency
- N_rec = N_due − N_cp
- 4-panel figure `figures/Exp3.pdf`: (a) recovery latency vs failure ratio, (b) latency breakdown, (c) reconstruction workload vs crash timing, (d) coverage with/without retransmission

### Code issues (current code is completely wrong)
- Uses 1,000 sensors / 10 fog (should be 5,000/50 for Scenario A)
- No Scenario B
- Only measures `recovery_latency_ms` (needs 5 decomposed latencies)
- No RMFR-NoDMC or Fixed-DMC variants
- N_rec not computed

### Changes needed
- `src/metrics.hpp`: add decomposed recovery latency fields
- `src/des_engine.cpp`: complete rewrite of `runExp3_FailureRate` to implement both scenarios and all variants
- `plots/generate_plots.py`: 4-panel figure

---

## Exp4 — Cost-Aware Adaptive Aggregation Granularity

### Paper spec (lines 4172–4270)
- Variants: Fixed-m (m∈{1,2,4,8,12,16}), Risk-Only, Adaptive (existing), Empirical Oracle
- Operating conditions: stable, burst, elevated-failure, reduced-capacity, combined
- Records per epoch: Cap_i, Risk_i, a_i, b_i, m*
- Computes: J_obs(m) = C_cp(m) + Risk*C_rec(m), G_opt optimality gap
- Oracle: retroactively picks argmin J_obs(m) over m∈[1,16]
- 4-panel figure `figures/Exp4.pdf`: (a) predicted vs measured cost, (b) selected granularity, (c) optimality gap, (d) checkpoint-reconstruction trade-off

### Code issues (current code is completely wrong)
- Current Exp4 just sweeps micro_slots and measures loss_exposure_fraction
- No Risk-Only or Oracle variants
- J_obs and G_opt not computed
- Operating conditions not varied

### Changes needed
- `src/des_engine.cpp`: complete rewrite of `runExp4_LossExposure`
- `src/metrics.hpp`: add Cap_i, Risk_i, a_i, b_i, m*, J_obs, G_opt fields
- `plots/generate_plots.py`: 4-panel figure

---

## Exp5 — Communication and Durable Checkpointing Overhead

### Paper spec (lines 4272–4341)
- Part 1: sensors 500–10,000, compare Full PLOSHA / Fixed-DMC / RMFR-NoDMC / ref24/ref37/ref38
- Part 2: 50 fog nodes, failure 2–20%, measure recovery traffic separately
- Decomposes: B_total = B_data + B_coord + B_rec
- Measures: durable storage, checkpoint-registration latency, KRM overhead, bytes per included report
- 4-panel figure `figures/Exp5.pdf`: (a) comm cost vs sensor population, (b) comm breakdown, (c) recovery traffic vs failure ratio, (d) durable storage and registration overhead

### Code issues
- Current code sweeps incomplete_micro_slots 1–10 (wrong x-axis)
- Only single PLOSHA variant
- No decomposed communication
- No durable storage measurement

### Changes needed
- `src/des_engine.cpp`: rewrite `runExp5_RecoveryComm` with sensor sweep + failure sweep
- `src/metrics.hpp`: add B_data, B_coord, B_rec fields; durable storage counter
- `plots/generate_plots.py`: 4-panel figure

---

## Exp6 — Aggregation Completeness, Correctness, and Availability

### Paper spec (lines 4343–end)
- 5,000 sensors, 50 fog nodes, failure 2–20% + communication disruptions
- Compares: Full PLOSHA, RMFR-NoDMC, Fixed-DMC, ref24/ref37/ref38
- Measures: V_i^rec = |R_rec|/|E|, E_sum = |Dec(C_final) − Σd_rid|, A_complete, A_service
- τ_app ∈ {0.80, 0.90, 0.95}
- E_sum requires Paillier decryption with secret key (approved)
- 4-panel figure `figures/Exp6.pdf`

### Code issues
- Current code is AFLTO on/off comparison (completely different)
- 1,000 sensors / 10 fog (should be 5,000/50)
- No E_sum, no A_complete, no A_service, no τ_app thresholds

### Changes needed
- `src/crypto/paillier.hpp/cpp`: expose `decrypt()` method
- `src/metrics.hpp`: add V_rec, e_sum, a_complete, a_service fields
- `src/des_engine.cpp`: complete rewrite of `runExp6_AFLTOAblation`
- `plots/generate_plots.py`: 4-panel figure

---

## Implementation order

1. `metrics.hpp/cpp` — add all new fields (N_due, decomposed latencies, B_data/coord/rec, etc.)
2. `config.hpp` — fix EXP1_ABLATION_FAILURE_RATE=0.0, add new flags
3. `paillier.hpp/cpp` — expose decrypt
4. `des_engine.cpp` — rewrite Exp1–Exp6 in order
5. `generate_plots.py` — 4-panel figures for all experiments
6. `run_benchmark.sh` — verify all phases still correct
7. Full benchmark run

---

## Stale files removed (this session)

```
cheatshett/   (whole folder)
docs/implementation_plan.md
docs/walkthrough.md
docs/new.md
docs/constant_line_analysis.md
docs/experiment_descriptions.md
docs/condition_test.md
newest.md
OverleafCompare.md
historical_reviewer_reports.md
plots/evaluation_graphs_explanation.md
schemes/plosha_rmfr/readme/experiment_review.md
schemes/plosha_rmfr/readme/fugkaew_implement_plan.md
schemes/plosha_rmfr/readme/README_MATH_ALIGNMENT.md
schemes/plosha_rmfr/src/des_engine.cpp.bak
```
