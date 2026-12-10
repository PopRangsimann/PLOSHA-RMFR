# External Baseline CSV Format

Each external baseline scheme (ref22=FedDQN, ref24=Robust-IIoT, ref37=FT-Workflow, ref38=FT-Serverless) must produce results in this format so `generate_plots.py` can plot them alongside PLOSHA.

---

## Standard sweep results (used by Exp2, Exp3, Exp5, Exp6)

File: `schemes/<scheme>/exp<N>_<name>/results.csv`

```
variable_value,primary_metric,std_primary,secondary_metric,std_secondary,...
```

### Exp2 — Scheduling (x = num_fog_nodes)
```
num_fog_nodes,workload_imbalance,std_workload_imbalance,scheduling_latency_ms,std_scheduling_latency,deadline_miss_ratio,std_deadline_miss_ratio
5,0.63,0.05,...
10,...
```

### Exp3 — Fault Recovery (x = failure_rate for Scenario A; x = injection_time for Scenario B)
```
failure_rate,recovery_latency_ms,std_recovery_latency
0.02,...
```

### Exp5 — Communication (x = num_sensors)
```
num_sensors,comm_overhead_KB,std_comm_overhead,b_data_KB,b_coord_KB,b_rec_KB
500,...
```

### Exp6 — Completeness (x = failure_rate)
```
failure_rate,aggregation_completeness,std_completeness,system_availability,std_availability
0.02,...
```

---

## Scheme names (used as legend labels)

| Folder | Label in plots |
|--------|----------------|
| `fed_dqn` | FedDQN (ref22) |
| `robust_iiot` | Robust-IIoT (ref24) |
| `fault_tolerant_workflow` | FT-Workflow (ref37) |
| `ft_serverless_edge` | FT-Serverless (ref38) |
| `plosha_rmfr` | PLOSHA-RMFR (Ours) |

---

## Notes
- All baselines use identical sensor datasets, epoch counts, failure rates, and seeds as PLOSHA.
- `std_*` columns use Bessel-corrected std over 30 seeds.
- Missing baseline columns are silently skipped by the plotter (baseline may not implement all metrics).
