# Full AWS SEV-SNP run (run 6, commit c2d0da2)

The statistics here come from one full benchmark run on AWS. It is superseded by run 8 (`docs/evidence/aws_run8/`), which the current figures in `References/figures/` use. Every experiment, Exp1-6, ran with 30 independent runs per point.

| | Machine A | Machine B |
|---|---|---|
| Role | SEV-SNP guest (primary, used for the figures) | native, for comparison |
| Instance type | c6a.4xlarge, us-east-2 | c6a.4xlarge, us-east-2 |
| Started (UTC) | 2026-12-14 20:32 | 2026-12-14 20:32 |
| Finished (UTC) | 2026-12-15 23:34 (~27 h) | 2026-12-15 16:32 (~20 h) |
| Exit | 0, "All checks passed" | 0, "All checks passed" |

The commit that ran is `c2d0da2`, on `fix/stale-route`. `aws/verify_full_run.sh` reported **FULL RUN VERIFIED**:
- The SEV-SNP tree passes `test_tee_hardware_snp.sh`.
- The native tree has no SNP evidence.
- Every run is at commit `c2d0da2`.
- Each experiment directory carries the calibration measured on its own machine, and the two calibrations differ.

In the Exp3 audit, `lost_not_resent` is 0 in all 4680 rows on both machines.

## Files

- `A/expN_summary.csv` and `B/expN_summary.csv`: per sweep point, the mean, 95% CI (Student t), and median/IQR of every metric.
- `A/expN_comparisons.csv` and `B/expN_comparisons.csv`: the full scheme against every other variant on matched runs, with:
  - mean difference
  - bootstrap 95% CI
  - paired permutation p-value
  - Holm-corrected p-value
- `A/exp5_tradeoff.csv` and `B/exp5_tradeoff.csv`: the Exp5 trade-off table.

All files were produced with `plots/plot_experiments.py` and `plots/stats.py` at their defaults (seed 20261210). The raw result trees are not committed.

## Significant comparisons (Holm, p < 0.05)

| Experiment | A (SEV-SNP) | B (native) |
|---|---|---|
| Exp1 | 93 / 132 | 90 / 132 |
| Exp2 | 142 / 210 | 112 / 210 |
| Exp3 | 376 / 780 | 390 / 780 |
| Exp4 | 385 / 420 | 341 / 420 |
| Exp5 | 336 / 400 | 327 / 400 |
| Exp6 | 167 / 300 | 188 / 300 |

## Not exported in this run

`RunAudit` counts the following during this run, but they are not written to `audit.csv`:
- `recovery_terminated`
- `restart_revoked_owner`
- `restart_revoked_slots`
- `lost_in_later_outage`
- `failover_inflight_slots`
- `stale_local_resync_skipped`

Their behaviour is covered by the `test_engine` sections and the planted faults (T11). Exporting them would need a change to the output format and a new run, which is left as a follow-up.
