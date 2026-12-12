# PLOSHA-RMFR hand-off

Status as of 2026-12-12. The remaining work is split into six GitHub issues; each one is self-contained (exact commands, branch names, and a "Done when" list of hard checks). Work them in order; step 3 can run in parallel.

Ground rules (from Peppo):
- `References/PLOSHA-RMFR.tex` is the source of truth; code must match it. The platform is **AMD SEV-SNP on AWS** (not SGX).
- Every piece of work is a GitHub issue delivered through a pull request linked with `Closes #N`.
- Every result needs an automatic hard check that fails on wrong output. Do not skip items and do not add "not done because" comments; if something is possible, do it.
- Never commit cloud credentials. Use your own AWS account for step 4.

## Steps

| Step | Issue | What | Done when (short) |
|---|---|---|---|
| 1 | {{I1}} | Push the evidence-fix commits (bundle `handoff/evidence-fixes.bundle`, tip `25912f4`) and open a PR stacked on #13 | 25912f4 on origin, PR open, `run_tests.sh --no-sgx` 10/10 suites, 52/52 planted faults |
| 2 | {{I2}} | Merge the PR stack in order: #7, #10, #11, #13, fix PR, then #9 (merge commits) | all six head commits are ancestors of `main` |
| 3 | {{I3}} | Define `\sample` (tex line 2371) and fix 2 overfull boxes | latexmk exit 0, no undefined control sequence |
| 4 | {{I4}} | Full Exp1-6 run on AWS SEV-SNP + native twin (c6a.4xlarge, us-east-2, ~7-12 h, ~$10-16) | `collect` ends `FULL RUN VERIFIED`, no instance left running |
| 5 | {{I5}} | Figures and statistics from the AWS results | Exp1-6.pdf and expN_stats.csv present, plot script exit 0 |
| 6 | {{I6}} | Flip the 2 PENDING-AWS traceability rows to MATCH; put AWS numbers into the paper | `verify_traceability.py` exit 0, 0 PENDING-AWS |

The full issue texts are also in `handoff/issues/i1.md` ... `i6.md`.

## Where things are

| Thing | Location |
|---|---|
| Paper | `References/PLOSHA-RMFR.tex` (a parameter table `tab:experimental-parameters` was added at lines 3889-3921 in the fix branch; tex lines after 3888 shift by +33) |
| Scheme code | `schemes/plosha_rmfr/src` (crypto, phases, DES engine, Exp1-6 runners; baselines Ref22/24/37/38 run inside the same engine) |
| Verification suite | `bash schemes/plosha_rmfr/src/tests/run_tests.sh [--no-sgx \| --snp-only]` (~1.5 h; run with `bash`, file is not executable) |
| Paper-to-code evidence | `docs/evidence/EVIDENCE.md`, `TRACEABILITY.md`, `traceability.tsv`, checked by `tests/verify_traceability.py` |
| AWS run | `aws/launch_full_run.sh` (launch / collect / status / cleanup), `aws/verify_full_run.sh`, `run_benchmark_snp.sh` |
| Figures / stats | `plots/plot_experiments.py`, `plots/stats.py` |

## Things to know

- Scenario tests are pinned to seeds in `tests/reference_calibration.txt`. Any change to engine behaviour can make a scenario stop exercising its case: re-probe seeds and rerun the planted faults whose assertions live in those sections.
- Peppo's decisions: ownership changes only by failover (no return to the home node); no flags that keep old behaviour ("no switch just for one version").
- Ref22 inference time = model time of (ops minus training ops), never "ms minus ms".
- Smoke findings to expect in the full run: Ref37 can beat PLOSHA in Exp2, Ref38 can beat full_rmfr recovery latency in Exp3, the Exp4 overload gap is heavy-tailed. Report what the data says.
- Issues #3, #4, #6, #8, #12 are the earlier tracking issues; close them when steps 4-6 are merged.
