#!/usr/bin/env python3
"""Statistical analysis for paper Experiments 1-6 (tex "Statistical Analysis").

For every sweep point it computes, at the independent-run level:
  - mean and 95% CI (Student t) of each result metric,
  - median and interquartile range of latency metrics,
  - paired comparisons of the full scheme against every other variant on
    matched runs (same seed): mean difference, bootstrap 95% CI of the
    difference, two-sided paired permutation (sign-flip) p-value,
  - Holm correction over all comparisons of the experiment; significance at
    p < 0.05.

Input: <results>/expN_*/epoch_records.csv. Output: <out>/expN_stats.csv.
"""
import argparse
import csv
import math
import os
import random
import sys
from collections import defaultdict

from scipy import stats

EXP = {
    1: ("exp1_ablation", "full_plosha", ["aggregation_latency_ms", "cpu_ms", "checkpoint_bytes", "g_reuse", "n_rec"]),
    2: ("exp2_scheduling", "plosha", ["workload_imbalance", "scheduling_latency_ms", "scheduler_cpu_ms",
                                      "training_cpu_ms", "queue_occupancy", "migrations", "deadline_miss_ratio"]),
    3: ("exp3_recovery", "full_rmfr", ["recovery_latency_ms", "detection_latency_ms", "reconstruction_latency_ms",
                                       "n_rec", "v_rec", "recovery_deadline_miss"]),
    4: ("exp4_granularity", "adaptive", ["j_obs", "c_cp", "c_rec", "m_selected"]),
    5: ("exp5_communication", "full_rmfr", ["b_total", "b_coord", "b_rec", "storage_bytes", "registration_latency_ms"]),
    6: ("exp6_completeness", "full_rmfr", ["v_rec", "a_complete", "a_service_090", "a_service_095",
                                           "a_service_100", "e_sum"]),
}
PERMUTATIONS = 20000
BOOTSTRAP = 5000


def run_means(path, metrics):
    """{point_labels(tuple): {run: {metric: mean over epochs that measured it}}}."""
    if not os.path.isfile(path):
        raise SystemExit(f"[stats] ERROR: missing {path}")
    with open(path, newline="") as f:
        rd = csv.DictReader(f)
        # Label columns precede "run" in the header.
        label_cols = rd.fieldnames[: rd.fieldnames.index("run")]
        acc = defaultdict(lambda: defaultdict(lambda: defaultdict(list)))
        for r in rd:
            key = tuple((c, r[c]) for c in label_cols)
            for m in metrics:
                if m not in r:
                    raise SystemExit(f"[stats] ERROR: metric {m} not in {path}")
                if r[m] != "":
                    acc[key][int(r["run"])][m].append(float(r[m]))
    out = {}
    for key, runs in acc.items():
        out[key] = {run: {m: sum(v) / len(v) for m, v in ms.items()} for run, ms in runs.items()}
    return out, label_cols


def ci95(xs):
    n = len(xs)
    m = sum(xs) / n
    if n < 2:
        return m, 0.0
    sd = math.sqrt(sum((x - m) ** 2 for x in xs) / (n - 1))
    return m, stats.t.ppf(0.975, n - 1) * sd / math.sqrt(n)


def quantile(xs, q):
    s = sorted(xs)
    pos = (len(s) - 1) * q
    lo, hi = math.floor(pos), math.ceil(pos)
    return s[lo] + (s[hi] - s[lo]) * (pos - lo)


def paired_permutation(d, rng):
    """Two-sided sign-flip permutation p-value for mean(d) = 0 (exact if n <= 16)."""
    n = len(d)
    obs = abs(sum(d))
    if n <= 16:
        cnt = 0
        for mask in range(1 << n):
            s = sum(x if (mask >> i) & 1 else -x for i, x in enumerate(d))
            cnt += abs(s) >= obs - 1e-12
        return cnt / (1 << n)
    cnt = 1
    for _ in range(PERMUTATIONS):
        s = sum(x if rng.random() < 0.5 else -x for x in d)
        cnt += abs(s) >= obs - 1e-12
    return cnt / (PERMUTATIONS + 1)


def bootstrap_ci(d, rng):
    n = len(d)
    means = sorted(sum(d[rng.randrange(n)] for _ in range(n)) / n for _ in range(BOOTSTRAP))
    return means[int(0.025 * BOOTSTRAP)], means[int(0.975 * BOOTSTRAP) - 1]


def holm(pvals):
    order = sorted(range(len(pvals)), key=lambda i: pvals[i])
    adj = [0.0] * len(pvals)
    running = 0.0
    for rank, i in enumerate(order):
        running = max(running, min(1.0, (len(pvals) - rank) * pvals[i]))
        adj[i] = running
    return adj


def analyse(e, results, out, seed):
    d, full, metrics = EXP[e]
    path = os.path.join(results, d, "epoch_records.csv")
    data, label_cols = run_means(path, metrics)
    rng = random.Random(seed)
    rows, comps = [], []
    for key, runs in sorted(data.items()):
        lab = dict(key)
        for m in metrics:
            xs = [runs[r][m] for r in sorted(runs) if m in runs[r]]
            if not xs:
                continue
            if len(xs) != len(runs):
                raise SystemExit(f"[stats] ERROR: {m} measured in only {len(xs)}/{len(runs)} runs at {lab}")
            mean, half = ci95(xs)
            rows.append({**lab, "metric": m, "mean": mean, "ci95_low": mean - half, "ci95_high": mean + half,
                         "median": quantile(xs, 0.5), "q1": quantile(xs, 0.25), "q3": quantile(xs, 0.75),
                         "runs": len(xs)})
        if lab.get("variant") == full:
            continue
        # Matched point of the full scheme: same labels except the variant
        # (and, for Exp4, the fixed-m label).
        ref_key = tuple((c, (full if c == "variant" else ("auto" if c == "fixed_m" else v))) for c, v in key)
        if ref_key not in data:
            # Every compared point has a matched point of the full scheme;
            # a missing one means the results are incomplete.
            raise SystemExit(f"[stats] ERROR: no matched {full} point for {lab}")
        ref = data[ref_key]
        if sorted(runs) != sorted(ref):
            raise SystemExit(f"[stats] ERROR: run sets differ between {lab} and its {full} reference")
        for m in metrics:
            in_v = [r for r in runs if m in runs[r]]
            in_ref = [r for r in ref if m in ref[r]]
            if not in_v and not in_ref:
                continue  # metric not defined at this point (e.g. recovery metrics without failures)
            if sorted(in_v) != sorted(in_ref):
                raise SystemExit(f"[stats] ERROR: {m} measured in {len(in_v)} runs of {lab} "
                                 f"but {len(in_ref)} runs of the {full} reference")
            common = sorted(in_v)
            if len(common) < 2:
                raise SystemExit(f"[stats] ERROR: {m} at {lab}: paired comparison needs >= 2 runs")
            diff = [ref[r][m] - runs[r][m] for r in common]
            if all(abs(x) < 1e-15 for x in diff):
                p, lo, hi = 1.0, 0.0, 0.0
            else:
                p = paired_permutation(diff, rng)
                lo, hi = bootstrap_ci(diff, rng)
            comps.append({**lab, "metric": m, "reference": full, "mean_diff_ref_minus_variant": sum(diff) / len(diff),
                          "boot_ci95_low": lo, "boot_ci95_high": hi, "p_perm": p, "pairs": len(common)})
    adj = holm([c["p_perm"] for c in comps])
    for c, a in zip(comps, adj):
        c["p_holm"] = a
        c["significant"] = "yes" if a < 0.05 else "no"
    os.makedirs(out, exist_ok=True)
    for name, data_rows in ((f"exp{e}_summary.csv", rows), (f"exp{e}_comparisons.csv", comps)):
        if not data_rows:
            continue
        cols = list(data_rows[0].keys())
        for r in data_rows:
            for c in r:
                if c not in cols:
                    cols.append(c)
        with open(os.path.join(out, name), "w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=cols)
            w.writeheader()
            w.writerows(data_rows)
        print(f"[stats] wrote {os.path.join(out, name)} ({len(data_rows)} rows)")


def exp5_tradeoff(results, out):
    """Checkpointing trade-off (tex 4362-4365): additional failure-free
    checkpoint traffic of DMC (full_rmfr - rmfr_nodmc, total bytes, scenario A
    at the scenario-B population) against the reconstruction traffic DMC
    avoids under failures (rmfr_nodmc - full_rmfr, B_rec, scenario B), as
    paired per-run differences with 95% CIs."""
    path = os.path.join(results, "exp5_communication", "epoch_records.csv")
    data, _ = run_means(path, ["b_total", "b_rec"])
    lab = {key: dict(key) for key in data}

    def find(**want):
        hits = [k for k, d in lab.items() if all(d.get(c) == v for c, v in want.items())]
        if len(hits) != 1:
            raise SystemExit(f"[stats] ERROR: exp5 trade-off needs exactly one point {want}, found {len(hits)}")
        return data[hits[0]]

    def paired(a, b, m):
        if sorted(a) != sorted(b):
            raise SystemExit("[stats] ERROR: exp5 trade-off run sets differ")
        d = [a[r][m] - b[r][m] for r in sorted(a)]
        if len(d) < 2:
            raise SystemExit("[stats] ERROR: exp5 trade-off needs >= 2 runs")
        return ci95(d)

    rows = []
    b_points = sorted({(d["sensors"], d["failure_ratio"]) for d in lab.values() if d.get("scenario") == "B"},
                      key=lambda x: float(x[1]))
    if not b_points:
        raise SystemExit("[stats] ERROR: exp5 has no scenario B points")
    for sensors, ratio in b_points:
        extra, extra_h = paired(find(scenario="A", variant="full_rmfr", sensors=sensors),
                                find(scenario="A", variant="rmfr_nodmc", sensors=sensors), "b_total")
        avoided, avoided_h = paired(find(scenario="B", variant="rmfr_nodmc", failure_ratio=ratio),
                                    find(scenario="B", variant="full_rmfr", failure_ratio=ratio), "b_rec")
        rows.append({"sensors": sensors, "failure_ratio": ratio,
                     "extra_checkpoint_bytes": extra, "extra_ci95": extra_h,
                     "avoided_reconstruction_bytes": avoided, "avoided_ci95": avoided_h,
                     "net_bytes_avoided": avoided - extra})
    os.makedirs(out, exist_ok=True)
    name = os.path.join(out, "exp5_tradeoff.csv")
    with open(name, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)
    print(f"[stats] wrote {name} ({len(rows)} rows)")
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--results", default="schemes/plosha_rmfr")
    ap.add_argument("--out", default="schemes/plosha_rmfr/stats")
    ap.add_argument("--exp", type=int, nargs="*", default=[1, 2, 3, 4, 5, 6])
    ap.add_argument("--seed", type=int, default=20261210)
    a = ap.parse_args()
    for e in a.exp:
        analyse(e, a.results, a.out, a.seed)
        if e == 5:
            exp5_tradeoff(a.results, a.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
