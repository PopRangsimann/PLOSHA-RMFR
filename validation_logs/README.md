# SEV-SNP port validation (2026-12-10, us-east-2, c6a.4xlarge, Ubuntu 24.04, commit 52690d0)

- `A_snp/`: instance i-017ab0806253978ff, `--cpu-options AmdSevSnp=enabled`.
  - `A_run_benchmark_snp.log`: `MODE=snp EXPERIMENTS=1 EPOCHS=1 RUN_BASELINES=0 run_benchmark_snp.sh`, incl. `run_tests.sh --snp-only` (2/2 passed).
  - `A_validation2.log`: Exp2 evidence from a second process, then `test_tee_hardware_snp.sh` over exp1 + exp2 (ALL PASSED, incl. negative self-test).
  - `A_failclosed.log`, `A_unverified/`: same binary without root, so the device can't be opened: `execution_mode: sev-snp-unverified`, no report files.
  - `plosha/schemes/plosha_rmfr/`: the evidence (`snp_report.bin`, `snp_pubkey.der`, `run_metadata.txt`, `snp_certs/vlek.pem`, test evidence log).
- `B_native/`: instance i-0031101e172916f09, same type without SEV-SNP.
  - `B_validation.log`: `run_benchmark_snp.sh` refuses (no /dev/sev-guest); runs record `execution_mode: native`; `test_sgx_provenance.sh sev-snp` and `test_tee_hardware_snp.sh` FAIL (exit 1).
  - `B_validation2.log`: `test_tee_hardware_snp.sh` with snpguest and a genuine VLEK present still FAILS (no evidence).
