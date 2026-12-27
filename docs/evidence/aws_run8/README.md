# AWS run 8 (code adf0e6e, 26-27 December 2026)

A = SEV-SNP, B = native; both c6a.4xlarge, us-east-2. Each platform was split over three
identical instances sharing one calibration (Exp3 / Exp2+5 / Exp1+4+6), 30 runs per point.
`verify_full_run.log`: exit 0, "FULL RUN VERIFIED". Its FAIL lines are the section that
checks that forged evidence is rejected.

Per platform: `exp*/results*.csv` (means and SDs), `exp*/audit.csv.gz` (per run),
`exp*/epoch_records.csv.gz` (per epoch), `stats/`, `figures/`, `tables_*.md` (mean and SE),
`*_run7_run8.txt` (comparison with run 7, e3ade17), `calibration_*.txt`.

Changed: the `host` line of the calibration files is redacted, so their hashes differ from
the ones recorded in the signed manifests.

Not included: attestation reports, VLEK certificates, public keys, signatures, manifests,
run_metadata.txt, instance logs, and the `*_native` copies of B's experiment directories.
