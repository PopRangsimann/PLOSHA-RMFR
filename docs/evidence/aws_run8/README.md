# Full AWS SEV-SNP run (run 8, commit adf0e6e)

The figures in `References/figures/Exp1.pdf` ... `Exp6.pdf` and the statistics here come from one full benchmark run on AWS (26-27 December 2026). Every experiment, Exp1-6, ran with 30 independent runs per point. It replaces run 6 (`docs/evidence/aws_run6/`), which ran before the recovery and reliability fixes, the host/500 fog speed and the return rule.

| | A | B |
|---|---|---|
| Role | SEV-SNP guests (primary, used for the figures) | native, for comparison |
| Instances | 3 x c6a.4xlarge, us-east-2 | 3 x c6a.4xlarge, us-east-2 |

On each platform the experiments were divided over the three instances: Exp3 / Exp2 and Exp5 / Exp1, Exp4 and Exp6. All three used the operation costs measured on one of them.

`aws/verify_full_run.sh` reported **FULL RUN VERIFIED** (`verify_full_run.log`). The FAIL lines in that log belong to the section that checks that forged evidence is rejected.

In the Exp3 audit, `lost_not_resent` is 0 in all 4680 rows on both platforms.

## Files

- `A/expN_summary.csv` and `B/expN_summary.csv`: per sweep point, the mean, 95% CI (Student t), and median/IQR of every metric.
- `A/expN_comparisons.csv` and `B/expN_comparisons.csv`: the full scheme against every other variant on matched runs, with the mean difference, bootstrap 95% CI, paired permutation p-value and Holm-corrected p-value.
- `A/exp5_tradeoff.csv` and `B/exp5_tradeoff.csv`: the Exp5 trade-off table.
- `A/tables.md` and `B/tables.md`: main metrics as tables (mean and SE).

The per-run and per-epoch data, the calibration files and the B figures are on the branch `data/aws-run8`.

## Significant comparisons (Holm, p < 0.05)

These count differences in either direction, not wins of the full scheme.

| Experiment | A (SEV-SNP) | B (native) |
|---|---|---|
| Exp1 | 120 / 132 | 131 / 132 |
| Exp2 | 121 / 210 | 121 / 210 |
| Exp3 | 471 / 780 | 467 / 780 |
| Exp4 | 339 / 420 | 394 / 420 |
| Exp5 | 360 / 400 | 359 / 400 |
| Exp6 | 152 / 300 | 56 / 300 |

## Reading the results

- The two platforms rank the schemes differently at high failure rates, because native cryptography leaves the nodes less loaded.
- Ref. [38] recovers faster than the full scheme in Exp3. In Exp6 the two are close: at 20% failures the full scheme is slightly ahead on A and slightly behind on B.
- In Exp2, NoRisk misses fewer deadlines than the full scheme. NoRisk uses Risk = 1 - Cap, while the full scheme uses 0.7 (1 - Cap) + 0.3 FE with the same thresholds, so NoRisk moves work away sooner.
- In Exp4, the analytical cost follows the measured cost in the stable case but not under overload, where queueing is not in the formula.
