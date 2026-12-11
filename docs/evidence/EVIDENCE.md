# Evidence: does the code match the paper?

Paper: `References/PLOSHA-RMFR.tex` (source of truth; only its SGX wording is stale, the main platform is AWS AMD SEV-SNP).
Code: the stacked pull requests #7 → #10 → #11 (cleanup, paper alignment, review fixes and in-engine baselines Ref22/24/37/38)
merged with #9 (SEV-SNP tooling). Base commits: `8a9cd3c` (#11 head) + `a311e92` (#9 head); the merge is clean.

## Short answer

Yes, for everything the experiments measure, with a list of exact differences below.

- **All 173 numbered and unnumbered equation environments** of the tex are mapped to code. A script refuses to pass if any
  equation is left out of the matrix.
- **234 claims** in total (173 equations, 19 protocol steps, 20 parameters, 10 experiment settings, 6 figures,
  3 platform statements, 2 tooling rows, 1 paper problem). Each one points to the exact code line and to a test that
  passed in the recorded log.
- **135 MATCH, 49 PROOF, 10 ANALYTIC, 13 DISCLOSE**: the code does what the tex says and a test proves it.
- **15 PARTIAL, 3 MISMATCH, 5 IMPLICIT, 1 ADDITION, 1 PAPER, 2 PENDING-AWS**: listed one by one below.
  Fixing them would raise overhead numbers (bytes, CPU) slightly; EQ-4403, EQ-1030, EXP2-TRAIN and EQ-3744 can
  also change reported results. The size is unknown until they are implemented and rerun.

Full per-row table with resolved `file:line` for every claim: [TRACEABILITY.md](TRACEABILITY.md) (generated).
Machine-readable matrix: [traceability.tsv](traceability.tsv). Test log: [logs/](logs/).

## How the evidence is built (and why it can't be a false positive)

1. **Matrix** (`traceability.tsv`): one row per claim, with the tex line, a piece of tex text that must be at that line,
   regexes that must find the implementing code, regexes that must *not* match (witnesses of a difference), and the
   test messages that check it.
2. **Verifier** (`schemes/plosha_rmfr/src/tests/verify_traceability.py`, test **T16**) fails unless, for every row:
   - the tex text is really at the cited tex line (equations: at the first line of that equation environment);
   - every equation environment in the tex is covered by a row;
   - every code regex resolves (exactly once where marked);
   - every witness regex does **not** match (so a difference that is later fixed, or a wrong row, fails loudly);
   - every test message exists in that test's source **and** appears as `pass: <message>` inside that test's section
     of this run's log, the section ends with `RESULT: PASS`, and no `FAIL` line carries it;
   - MATCH rows have code and a test; PARTIAL/MISMATCH rows have a witness; every non-MATCH row says why.
3. **Verifier self-test** (`--selftest`): 14 planted corruptions (equation row deleted, tex shifted one line, code line
   deleted, pass line removed from the log, FAIL line added, section result flipped, test message renamed, fixed
   mismatch, mismatch without witness, MATCH without test, missing note, duplicate id, over-matching regex). Each must
   be reported, or T16 fails.
4. **New tests written for this evidence** (independent of the code's own tests):
   - **T14** `test_paper_trace.cpp`: Phase I (nonce layout, HMAC, AEAD, plaintext range, 2048-bit Paillier),
     homomorphic identities, partition identities, AFLTO bound, engine invariants (validity, coverage, checkpoint
     admission, B_total decomposition, checkpoint byte formula), outage behaviour (loss bound with a = 2 slots,
     generation fencing, reconstruction correctness), experiment settings, every undisclosed parameter, the test
     runner, and every `tex N` citation in code comments (with its own planted-drift checks). Mismatch rows are
     backed by tests that prove the difference exists (for example EXP2-TRAIN: training CPU is measured but absent
     from the outputs).
   - **T15** `test_stats.py`: `plots/stats.py` against the Statistical Analysis paragraph (t-based 95% CI with n = 30,
     IQR, exact paired permutation p-value, bootstrap CI, Holm step-down, alpha 0.05).
5. The existing suites still run: T2 equations, T3 crypto, T4 engine and Exp1-6 configuration, T10 removed items,
   T11 planted faults (28 mutations in the code; each must be caught by a named assertion), T12 reproducibility,
   T13 SEV-SNP tooling self-test.

Run it yourself: `cd schemes/plosha_rmfr/src/tests && bash run_tests.sh --no-sgx`
(T16 writes `docs/evidence/TRACEABILITY.md` from the run's own log).

## Test results

One `run_tests.sh --no-sgx` run on commit `7a56954` (tree clean), log
[`logs/2026-12-11T071605Z.log`](logs/2026-12-11T071605Z.log). **10 of 10 suites passed, ALL TESTS PASSED.**
T7/T8 (Gramine-SGX hardware) are not part of this run; the SEV-SNP hardware checks (T1+T6, T8-SNP) run on the AWS
instance with `--snp-only`.

| Suite | What it checks | Hard checks passed | Result |
|---|---|---|---|
| T2 | Paper equations (Phase II-V) vs hand-computed values | 102 | PASS |
| T3 | Cryptographic layer (Paillier, AES-GCM, HMAC, ECDSA) | 26 | PASS |
| T4 | End-to-end engine and Exp1-6 configuration | 804 | PASS |
| T10 | No references to removed items | 65 | PASS |
| T11 | Planted faults in the code are each caught by a named assertion | 28 of 28 | PASS |
| T12 | Same seed and calibration give identical result files on 1 or 3 threads | 4 files, 0 differences | PASS |
| T13 | SEV-SNP tooling self-test on synthetic evidence | 57 | PASS |
| T14 | Paper trace (new) | 75 | PASS |
| T15 | Statistical analysis (new) | 8 | PASS |
| T16 | Traceability matrix: 173/173 equations, 234/234 rows, 14/14 planted corruptions caught (new) | 18 | PASS |

T13 needs `xxd` on the machine (Ubuntu package `xxd`).

## Where the code differs from the paper

### Differences in the protocol

The security checks here only reject replayed, late or out-of-range messages, which the simulation never sends, so
completeness and correctness results stay the same. Implementing them adds bytes and CPU, so overhead numbers would
rise slightly; EQ-4403 (deadline grace) and EQ-1030 (assessment scope) can also change A_complete and timing.

| Row | Tex | What the tex says | What the code does |
|---|---|---|---|
| EQ-833 | 833 | SR = (i, e, q, t, W, Q) | Signed message carries (i, q, W, Q, L): no epoch, no timestamp, plus L (which the tex says the KRM measures itself). |
| EQ-843 | 843 | Signature over H(STAT ‖ SR) | ECDSA signature without the STAT domain tag. |
| EQ-851 | 851 | Accept SR only if e = e_cur, q > q_last, Fresh, RangeValid | Only signature and attestation are checked. |
| EQ-2951 | 2951 | Replay resistance | Report and checkpoint replay rejected; status-report sequence numbers not checked (EQ-851). |
| EQ-689, EQ-2630 | 689, 2630 | KRM enforces \|E\|·d_max < n_P per manifest | Not checked in code; holds numerically for every configured point (300 · 65535 ≪ 2^2047), which T14 checks. |
| S-I2c | 622 | Rotate keys before counter exhaustion | No check; 64-bit counter cannot wrap in a run (≤ 90 encryptions per sensor). |
| EQ-1030 | 1030 | Status classification decides which nodes are assessed | `classify()` is implemented and tested but not called; every open domain-epoch is assessed every 5 s (a superset). |
| EQ-1765 | 1765 | DSP carries Pred_l; credential binds the recipient enclave | Signed DSP has neither (delivery is over the recipient's attested channel). |
| EQ-1905 | 1905 | FSM built from the registry and signed | Only counted as bytes; the replacement reads the registry directly. |
| EQ-2802 | 2802 | Recipient checks credential expiry | Expiry never checked; the KRM deadline gate stops late operations instead. |
| EQ-2083 | 2083 | Commitment T includes Owner, h, R_final, V_rec, Mode, Rel, RecStatus | Signed commitment carries (i, e, g, C_final, \|R_final\|) only. |
| EQ-2094 | 2094 | Cloud verifies signature, generation, uniqueness | Signed and counted, cloud check not modeled. |
| EQ-4403 | 4436 | Commit = finalized before the deadline | Accepts up to 1.0 s after the deadline and needs ≥ 1 included report. |
| ADD-1 | 1891-1901 | Ownership changes only by failover | Code also moves a domain back to its home node at the next epoch (generation +1, new key). |

### Differences in what the experiments report

| Row | Tex | What the tex says | What the code does |
|---|---|---|---|
| EXP2-TRAIN | 4095-4098 | Inference cost is part of scheduling overhead; baseline training cost reported separately | Both are measured but not written to any output; baselines' decision CPU is not charged to the clock. |
| EQ-3744 | 3744 | B_del is recovery traffic (tab:commcost) | Delegation traffic is counted in B_coord, so Exp5's B_rec excludes it. |
| EXP5-TRADE | 4363-4366 | Compare extra checkpoint traffic with reconstruction traffic avoided | Inputs measured, comparison not computed. |
| FIG-5 | 4380-4383 | Panel (d): storage and registration overhead | Registration latency measured, not plotted. |

### Named in the tex but kept as separate fields (IMPLICIT)

O_init (EQ-792), Agg_i (EQ-1564), RecStatus (EQ-2033), Rec_i (EQ-2043), FB_i (EQ-2232): every field exists and is
tested; the tuple is not serialized because RMFR and AFLTO run in the same KRM process.

### Only observable on AWS (PENDING-AWS)

PLAT-HW (c6a.4xlarge, EPYC 7R13, SEV-SNP at VMPL0) and PLAT-CHAIN (VLEK → ASVK → ARK). Configured in the scripts and
self-tested on synthetic evidence (T13); confirming them needs the AWS run, which has not been started.

## The missing parameter table

Tex line 3883 cites `Table~\ref{tab:experimental-parameters}`, but the tex has no table with that label, so LaTeX
prints "??" (row PAR-TABLE; the verifier fails if a `\label{tab:experimental-parameters}` appears without the row
being updated). Every value the table should hold is fixed in `config.hpp` and pinned by a T14 `[PARAM-*]` test:

| Row | Value in the code (each pinned by the named T14 check) |
|---|---|
| DIS-WORK | [PARAM-WORKLOAD] Delta = 60 s, 2 reports per sensor per epoch |
| DIS-SPEED | [PARAM-SPEED] fog node speed = host core / 1000 |
| DIS-NET | [PARAM-NET] sensor-fog 5 ms, fog-cloud 20 ms, KRM 10 ms, 100 Mbit/s uplink |
| DIS-TIME | [PARAM-TIMING] heartbeat 1 s, T_hb 3 s, telemetry 5 s, T_cp 2 s, recovery deadline 30 s, T_cool 5 s, assessment 5 s |
| DIS-BUDGET | [PARAM-BUDGET] B_max 3, B_fail 2, c_min 0.2, c_0 0.1, queue 64, L_max 1 s |
| DIS-W2 | [PARAM-W2] alpha 0.3, omega 1/3 each, eta 0.7/0.3 |
| DIS-WR | [PARAM-WR] rho 0.5/0.25/0.25, alpha_c,r,k 1/3, beta_r 0.7, lambda 0.5/0.5 |
| DIS-TAU | [PARAM-TAU] tau(0) = [0.8, 0.45, 0.2, 0.3, 0.6, 0.2] |
| DIS-AFLTO | [PARAM-AFLTO] omega 0.5/0.5, gamma 0.8, alpha_h 0.6, kappa 1/3, targets 0.95/0.3/0.9, eps 0.01, delta 0.05, mu 0.02 |
| DIS-BPV | [PARAM-CRYPTO] BPV pool 2048, subset 16, d_max 65535 |
| DIS-EXP2 | [EXP2-DEGRADE] Exp2 degraded nodes run at 0.25 x speed (value not stated in the tex) |
| DIS-EXP4 | [PARAM-EXP4] Exp4 conditions: elevated risk Rel(0)=0.5 + 1 failure, reduced capacity 0.5x, burst 1.5x, overload 1.5x + 0.5x + 1 failure |
| DIS-EXP6 | [EXP6-DISRUPT] Exp6 disruption probability 0.001 per report (value not stated in the tex) |

## Fixed while building this evidence

- `run_tests.sh --no-sgx` now skips T7/T8 as its usage text says (before, a run off SGX hardware could never report
  ALL TESTS PASSED).
- The SEV-SNP tex edit (#9) moved every tex line after 3803 by 15. Nineteen `tex N` comments in the code pointed at
  the wrong text; they are updated, and T14 now pins all 72 citations to their tex text.
