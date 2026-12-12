#!/usr/bin/env python3
"""T15: plots/stats.py implements the Statistical Analysis paragraph of the
tex (means with 95% CI, median/IQR, paired permutation tests, bootstrap CI of
the effect, Holm correction, p < 0.05). Expected values are computed here
independently of stats.py."""
import math
import os
import random
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "..", "..", "plots"))
import stats as S  # noqa: E402

failures = 0


def check(cond, msg):
    global failures
    if cond:
        print(f"  pass: {msg}")
    else:
        print(f"  FAIL [test_stats.py] {msg}", file=sys.stderr)
        failures += 1


print("\n[Statistical analysis (tex 3928-3944)]")
# 95% CI half-width = t_{0.975, n-1} s / sqrt(n); t_{0.975,29} = 2.045229642...
xs = [float(i) for i in range(30)]
m, h = S.ci95(xs)
sd = math.sqrt(sum((x - 14.5) ** 2 for x in xs) / 29)
check(abs(m - 14.5) < 1e-12 and abs(h - 2.0452296421327034 * sd / math.sqrt(30)) < 1e-9,
      "[STAT-CI] 95% CI uses Student t with n-1 = 29 degrees of freedom")
check(abs(S.quantile([1, 2, 3, 4, 5], 0.5) - 3) < 1e-12 and abs(S.quantile([1, 2, 3, 4], 0.25) - 1.75) < 1e-12,
      "[STAT-IQR] median and quartiles by linear interpolation")
# Exact sign-flip test: d = [1]*5 -> only the all-plus and all-minus flips are as extreme: p = 2/32.
check(abs(S.paired_permutation([1.0] * 5, random.Random(1)) - 2 / 32) < 1e-12,
      "[STAT-PERM] exact paired sign-flip permutation p-value (2/32 for five equal differences)")
check(abs(S.paired_permutation([1.0, -1.0] * 4, random.Random(1)) - 1.0) < 1e-12,
      "[STAT-PERM] symmetric differences give p = 1")
lo, hi = S.bootstrap_ci([2.0] * 30, random.Random(1))
check(lo == 2.0 and hi == 2.0, "[STAT-BOOT] bootstrap CI of a constant difference is that constant")
lo, hi = S.bootstrap_ci([float(i) for i in range(30)], random.Random(7))
check(lo < 14.5 < hi, "[STAT-BOOT] bootstrap 95% CI brackets the mean")
# Holm: p = [0.01, 0.04, 0.03] -> sorted 0.01*3=0.03, 0.03*2=0.06, 0.04*1 -> max(0.06,0.04)=0.06
adj = S.holm([0.01, 0.04, 0.03])
check(all(abs(a - b) < 1e-12 for a, b in zip(adj, [0.03, 0.06, 0.06])), "[STAT-HOLM] Holm step-down adjustment")
src = open(os.path.join(HERE, "..", "..", "..", "..", "plots", "stats.py")).read()
check('c["significant"] = "yes" if a < 0.05 else "no"' in src and 'adj = holm([c["p_perm"] for c in comps])' in src,
      "[STAT-ALPHA] significance is Holm-adjusted p < 0.05")

print("\n[Exp5 checkpointing trade-off and panel (d) (tex 4362-4365, 4380-4383)]")
import csv  # noqa: E402
import tempfile  # noqa: E402

with tempfile.TemporaryDirectory() as tmp:
    d5 = os.path.join(tmp, "exp5_communication")
    os.makedirs(d5)
    # Per-run, per-epoch records: A (no failures) at 1000 sensors, B at ratios 0.1 / 0.2.
    # DMC costs +100 B per epoch without failures; it saves 1000 B (0.1) / 2500 B (0.2) of B_rec.
    rows = []
    for run in range(4):
        for ep in range(3):
            j = run * 10 + ep  # same jitter for both variants: paired differences are exact
            for v, tot in (("full_rmfr", 5100 + j), ("rmfr_nodmc", 5000 + j)):
                rows.append(dict(scenario="A", variant=v, sensors="1000", failure_ratio="0", run=run, epoch=ep,
                                 b_total=tot, b_rec=0))
            for ratio, saved in (("0.1", 1000), ("0.2", 2500)):
                for v, rec in (("full_rmfr", 300 + j), ("rmfr_nodmc", 300 + saved + j)):
                    rows.append(dict(scenario="B", variant=v, sensors="1000", failure_ratio=ratio, run=run, epoch=ep,
                                     b_total=9000, b_rec=rec))
    with open(os.path.join(d5, "epoch_records.csv"), "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)
    out = S.exp5_tradeoff(tmp, os.path.join(tmp, "stats"))
    ok = [(r["failure_ratio"], round(r["extra_checkpoint_bytes"], 9), round(r["avoided_reconstruction_bytes"], 9),
           round(r["net_bytes_avoided"], 9)) for r in out] == [("0.1", 100.0, 1000.0, 900.0), ("0.2", 100.0, 2500.0, 2400.0)]
    check(ok and all(r["extra_ci95"] == 0.0 and r["avoided_ci95"] == 0.0 for r in out),
          "[EXP5-TRADE] extra failure-free checkpoint bytes vs reconstruction bytes avoided, per failure ratio")
    check(os.path.isfile(os.path.join(tmp, "stats", "exp5_tradeoff.csv")), "[EXP5-TRADE] exp5_tradeoff.csv written")

    # Panel (d): storage and registration latency on two stacked axes.
    import matplotlib  # noqa: E402
    matplotlib.use("Agg")
    import plot_experiments as P  # noqa: E402
    order = ["rmfr_nodmc", "fixed_dmc", "full_rmfr", "ref24_ppda", "ref37_ftws", "ref38_ftsec"]
    cols = ["b_total", "b_data", "b_coord", "b_rec", "storage_bytes", "registration_latency_ms"]

    def table(path, key, xs):
        with open(path, "w", newline="") as fh:
            w = csv.writer(fh)
            w.writerow(["variant", key, "runs"] + cols + ["std_" + c for c in cols])
            for i, v in enumerate(order):
                for x in xs:
                    w.writerow([v, x, 30] + [1000.0 * (i + 1)] * 4 + [2000.0 * (i + 1), 0.5 * (i + 1)] + [0.0] * 6)
    table(os.path.join(d5, "results_sensors.csv"), "sensors", [500, 1000])
    table(os.path.join(d5, "results_recovery.csv"), "failure_ratio", [0.1, 0.2])
    figs = []
    P.save = lambda fig, out, name: figs.append((fig, name))
    P.exp5(tmp, tmp)
    labels = {}
    if figs:
        for ax in figs[0][0].get_axes():
            labels[ax.get_ylabel()] = ax
    reg = labels.get("Registration (ms)")
    sto = labels.get("Storage (KB)")
    ys = sorted(round(float(c.lines[0].get_ydata()[0]), 9) for c in reg.containers) if reg else []
    check(sto is not None and reg is not None and ys == [0.5 * (i + 1) for i in range(6)],
          "[FIG-5] panel (d) plots durable storage and registration latency for all six schemes")
    check(sto is not None and "Durable storage and registration overhead" in sto.get_title(loc="left"),
          "[FIG-5] panel (d) titled as in the tex")

if failures:
    print(f"\nFAIL ({failures} assertion(s))", file=sys.stderr)
    sys.exit(1)
print("\nPASS")
