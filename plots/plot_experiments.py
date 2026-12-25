#!/usr/bin/env python3
"""Figures for paper Experiments 1-6 (References/figures/Exp1.pdf ... Exp6.pdf).

Reads the PLOSHA-RMFR outputs written by `plosha_rmfr --experiment N`
(results*.csv: mean, std over independent runs, runs) and draws the four
panels named in each figure caption of PLOSHA-RMFR.tex. Error bars are 95%
confidence intervals over independent runs (Student t).

Usage:
    python3 plots/plot_experiments.py --results schemes/plosha_rmfr \
        --out References/figures [--exp 1 2 ...]

Every value plotted is read from the files; a missing file or column is an
error, so a figure can never be drawn from partial data.
"""
import argparse
import csv
import math
import os
import sys
from collections import defaultdict

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
from scipy import stats  # noqa: E402

# Categorical slots in fixed order (validated palette, light mode).
SLOTS = ["#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac", "#008a17", "#6a4ce2", "#ec4647"]
MARKERS = ["o", "s", "^", "D", "v", "P", "X", "*"]
INK, INK2, GRID = "#191919", "#666666", "#e6e6e6"

LABEL = {
    "flat_epoch": "Flat-Epoch", "fixed_slot": "Fixed-Slot", "adaptive_slot": "Adaptive-Slot",
    "fixed_dmc": "Fixed-DMC", "full_plosha": "Full PLOSHA", "rmfr_nodmc": "RMFR-NoDMC",
    "full_rmfr": "Full RMFR", "plosha": "PLOSHA-RMFR", "reactive": "Reactive", "norisk": "NoRisk",
    "adaptive": "Adaptive", "risk_only": "Risk-Only", "fixed": "Fixed-m",
    "ref22_feddqn": "Ref. [22]", "ref24_ppda": "Ref. [24]", "ref37_ftws": "Ref. [37]", "ref38_ftsec": "Ref. [38]",
}
# Colour follows the entity, never its rank.
COLOR = {
    "full_plosha": SLOTS[0], "full_rmfr": SLOTS[0], "plosha": SLOTS[0], "adaptive": SLOTS[0],
    "fixed_dmc": SLOTS[1], "reactive": SLOTS[1], "risk_only": SLOTS[1],
    "rmfr_nodmc": SLOTS[2], "norisk": SLOTS[2], "adaptive_slot": SLOTS[2],
    "fixed_slot": SLOTS[3], "flat_epoch": SLOTS[6], "oracle": SLOTS[5],
    # External baselines (never in the same figure as fixed_slot / oracle).
    "ref22_feddqn": SLOTS[4], "ref24_ppda": SLOTS[5], "ref37_ftws": SLOTS[3], "ref38_ftsec": SLOTS[7],
}
MARK = {k: MARKERS[i % len(MARKERS)] for i, k in enumerate(COLOR)}

plt.rcParams.update({
    "font.family": "serif", "font.size": 9, "axes.labelsize": 9, "legend.fontsize": 7.5,
    "axes.edgecolor": INK2, "axes.labelcolor": INK, "xtick.color": INK2, "ytick.color": INK2,
    "axes.grid": True, "grid.color": GRID, "grid.linewidth": 0.6, "axes.axisbelow": True,
    "lines.linewidth": 2.0, "lines.markersize": 5, "legend.frameon": False,
})


class DataError(Exception):
    pass


def read_csv(path):
    if not os.path.isfile(path):
        raise DataError(f"missing {path}")
    with open(path, newline="") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        raise DataError(f"empty {path}")
    return rows


def need(row, col, path):
    if col not in row or row[col] == "":
        raise DataError(f"column '{col}' missing in {path}")
    return float(row[col])


def ci95(std, n):
    if n < 2:
        return 0.0
    return stats.t.ppf(0.975, n - 1) * std / math.sqrt(n)


def series(rows, path, metric, x, where=None, key="variant", scale=1.0):
    """{key: sorted [(x, mean, ci)]} for rows matching `where`."""
    out = defaultdict(list)
    for r in rows:
        if where and any(r.get(k) != v for k, v in where.items()):
            continue
        n = int(need(r, "runs", path))
        out[r[key]].append((float(r[x]), need(r, metric, path) * scale,
                            ci95(need(r, "std_" + metric, path), n) * scale))
    if not out:
        raise DataError(f"no rows for {metric} with {where} in {path}")
    return {k: sorted(v) for k, v in out.items()}


def dodged(xs, i, n, logx=False):
    """Shift series i of n sideways by a small, fixed step so that series with
    (near-)identical values stay visible side by side instead of hiding each
    other. Display only: the plotted values are unchanged."""
    if n < 2 or len(xs) < 2:
        return list(xs)
    off = (i - (n - 1) / 2.0) * 0.012
    if logx:
        f = (max(xs) / min(xs)) ** off
        return [x * f for x in xs]
    return [x + off * (max(xs) - min(xs)) for x in xs]


def draw(ax, data, order, xlabel, ylabel, title, logy=False, style=None, logx=False, dodge=True):
    for i, k in enumerate(order):
        if k not in data:
            raise DataError(f"series '{k}' missing for {title}")
        xs, ys, es = zip(*data[k])
        if dodge:
            xs = dodged(xs, i, len(order), logx)
        ls = style(k) if style else "-"
        ax.errorbar(xs, ys, yerr=es, label=LABEL.get(k, k), color=COLOR.get(k, INK), marker=MARK.get(k, "o"),
                    linestyle=ls, capsize=2, elinewidth=1, markeredgecolor="white", markeredgewidth=0.8,
                    linewidth=1.6, alpha=0.95)
    ax.set_xlabel(xlabel)
    ax.set_ylabel(ylabel)
    ax.set_title(title, fontsize=9, color=INK, loc="left")
    if logy:
        ax.set_yscale("log")
    if logx:
        from matplotlib.ticker import FixedLocator, FuncFormatter, NullLocator
        xs_all = sorted({float(x) for k in order for x, _, _ in data[k]})
        ax.set_xscale("log")
        ax.xaxis.set_major_locator(FixedLocator(xs_all))
        ax.xaxis.set_minor_locator(NullLocator())
        ax.xaxis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:,.0f}"))
        for t in ax.get_xticklabels():
            t.set_fontsize(7)
            t.set_rotation(30)


def figure(n):
    fig, axs = plt.subplots(2, 2, figsize=(7.2, 5.2))
    return fig, axs.flatten()


def top_legend(fig, ax, extra=()):
    """One legend for the whole figure, above the panels, so it never covers data."""
    h, l = ax.get_legend_handles_labels()
    h, l = h + [e[0] for e in extra], l + [e[1] for e in extra]
    fig.legend(h, l, loc="upper center", ncol=len(h) if len(h) <= 6 else (len(h) + 1) // 2, fontsize=7.5,
               bbox_to_anchor=(0.5, 1.0), handlelength=2.2, columnspacing=1.2)
    fig._top_legend = 0.94 if len(h) <= 6 else 0.90


def bar_legend(ax, ncol):
    """Stacked-bar legend in headroom above the bars instead of over them."""
    lo, hi = ax.get_ylim()
    ax.set_ylim(lo, hi * 1.45)
    ax.legend(fontsize=6.5, ncol=ncol, loc="upper center", columnspacing=1.0, handlelength=1.5)


def bar_names(ax):
    """Scheme names under stacked bars: rotated so neighbours do not overlap."""
    for t in ax.get_xticklabels():
        t.set_rotation(25)
        t.set_ha("right")
        t.set_rotation_mode("anchor")
        t.set_fontsize(7)


def save(fig, out, name):
    fig.tight_layout(rect=(0, 0, 1, fig._top_legend) if getattr(fig, "_top_legend", None) else None)
    path = os.path.join(out, name)
    fig.savefig(path)
    plt.close(fig)
    print(f"[plots] wrote {path}")


def exp1(res, out):
    d = os.path.join(res, "exp1_ablation")
    pa, pb = os.path.join(d, "results_scalability.csv"), os.path.join(d, "results_failure.csv")
    A, B = read_csv(pa), read_csv(pb)
    order = ["flat_epoch", "fixed_slot", "adaptive_slot", "fixed_dmc", "full_plosha"]
    fig, ax = figure(4)
    draw(ax[0], series(A, pa, "aggregation_latency_ms", "sensors"), order, "Sensors (log scale)", "Latency (ms)",
         "(a) Aggregation latency", logx=True)
    draw(ax[1], series(A, pa, "cpu_ms", "sensors", scale=1e-3), order, "Sensors (log scale)",
         "CPU time per epoch (s)", "(b) CPU time", logx=True)
    draw(ax[2], series(B, pb, "g_reuse", "failure_fraction"), order, "Failure point (fraction of epoch)",
         r"$G_{\mathrm{reuse}}$", "(c) Checkpoint-reuse ratio")
    draw(ax[3], series(B, pb, "n_rec", "failure_fraction"), order, "Failure point (fraction of epoch)",
         r"$N_{\mathrm{rec}}$ (reports)", "(d) Reconstruction workload")
    top_legend(fig, ax[0])
    save(fig, out, "Exp1.pdf")


def exp2(res, out):
    d = os.path.join(res, "exp2_scheduling")
    p = os.path.join(d, "results.csv")
    R = read_csv(p)
    order = ["plosha", "reactive", "norisk", "ref22_feddqn", "ref37_ftws", "ref38_ftsec"]
    fig, ax = figure(4)
    draw(ax[0], series(R, p, "workload_imbalance", "fog_nodes"), order, "Fog nodes", r"$I_W$",
         "(a) Workload imbalance")
    draw(ax[1], series(R, p, "scheduling_latency_ms", "fog_nodes"), order, "Fog nodes", "Latency (ms)",
         "(b) Scheduling latency")
    # (c) per-epoch trajectory at the largest configuration, mean and 95% CI over runs.
    pe = os.path.join(d, "epoch_records.csv")
    E = read_csv(pe)
    nmax = max(int(r["fog_nodes"]) for r in E)
    traj = defaultdict(lambda: defaultdict(list))
    for r in E:
        if int(r["fog_nodes"]) == nmax and r["workload_imbalance"] != "":
            traj[r["variant"]][int(r["epoch"])].append(float(r["workload_imbalance"]))
    data = {}
    for v, byep in traj.items():
        pts = []
        for e, vals in sorted(byep.items()):
            m = sum(vals) / len(vals)
            sd = (sum((x - m) ** 2 for x in vals) / (len(vals) - 1)) ** 0.5 if len(vals) > 1 else 0.0
            pts.append((e, m, ci95(sd, len(vals))))
        data[v] = pts
    draw(ax[2], data, order, "Epoch", r"$I_W(t)$", f"(c) Runtime imbalance ({nmax} nodes)")
    for x, txt in ((12, "burst"), (21, "degradation")):
        ax[2].axvline(x, color=INK2, linewidth=0.8, linestyle=":")
        ax[2].text(x + 0.3, ax[2].get_ylim()[1], txt, va="top", fontsize=7, color=INK2)
    draw(ax[3], series(R, p, "deadline_miss_ratio", "fog_nodes"), order, "Fog nodes", "Deadline-miss ratio",
         "(d) Deadline-miss ratio")
    top_legend(fig, ax[0])
    save(fig, out, "Exp2.pdf")


def exp3(res, out):
    d = os.path.join(res, "exp3_recovery")
    pa, pb = os.path.join(d, "results_failure_rate.csv"), os.path.join(d, "results_crash_timing.csv")
    A, B = read_csv(pa), read_csv(pb)
    order = ["rmfr_nodmc", "fixed_dmc", "full_rmfr", "ref24_ppda", "ref37_ftws", "ref38_ftsec"]
    fig, ax = figure(4)
    draw(ax[0], series(A, pa, "recovery_latency_ms", "failure_ratio", where={"retransmission": "on"}, scale=1e-3),
         order, "Failure ratio", "Recovery latency (s)", "(a) Recovery latency vs failure ratio")
    # (b) breakdown at the largest failure ratio, retransmission on.
    parts = [("detection_latency_ms", "Detection"), ("ownership_latency_ms", "Ownership"),
             ("key_provisioning_latency_ms", "Key provisioning"), ("restore_latency_ms", "Checkpoint restore"),
             ("reconstruction_latency_ms", "Reconstruction")]
    fmax = max(float(r["failure_ratio"]) for r in A)
    rows = {r["variant"]: r for r in A if r["retransmission"] == "on" and float(r["failure_ratio"]) == fmax}
    bottoms = [0.0] * len(order)
    for i, (col, name) in enumerate(parts):
        vals = [need(rows[v], col, pa) / 1000.0 for v in order]
        ax[1].bar([LABEL[v] for v in order], vals, bottom=bottoms, color=SLOTS[i], label=name,
                  edgecolor="white", linewidth=1.0, width=0.6)
        bottoms = [b + v for b, v in zip(bottoms, vals)]
    ax[1].set_ylabel("Latency (s)")
    ax[1].set_title(f"(b) Recovery latency breakdown ({fmax:.0%} failed)", fontsize=9, loc="left")
    bar_names(ax[1])
    bar_legend(ax[1], 2)
    draw(ax[2], series(B, pb, "n_rec", "failure_fraction", where={"retransmission": "on"}), order,
         "Crash time (fraction of epoch)", r"$N_{\mathrm{rec}}$ (reports)", "(c) Reconstruction workload vs crash timing")
    on = series(B, pb, "v_rec", "failure_fraction", where={"retransmission": "on"})
    off = series(B, pb, "v_rec", "failure_fraction", where={"retransmission": "off"})
    data = {}
    for v in order:
        data[v + "|on"], data[v + "|off"] = on[v], off[v]
    for i, v in enumerate(order):
        for mode, ls in (("on", "-"), ("off", "--")):
            xs, ys, es = zip(*data[v + "|" + mode])
            xs = dodged(xs, i, len(order))
            ax[3].errorbar(xs, ys, yerr=es, color=COLOR[v], marker=MARK[v], linestyle=ls, capsize=2,
                           linewidth=1.6 if mode == "on" else 1.2, alpha=1.0 if mode == "on" else 0.7,
                           label=f"{LABEL[v]} ({'retx' if mode == 'on' else 'no retx'})",
                           markeredgecolor="white", markeredgewidth=0.8)
    ax[3].set_xlabel("Crash time (fraction of epoch)")
    ax[3].set_ylabel(r"$V^{rec}$")
    ax[3].set_title("(d) Coverage with and without retransmission", fontsize=9, loc="left")
    # Colours are the schemes of the figure legend; line style tells retransmission on/off.
    from matplotlib.lines import Line2D
    ax[3].legend([Line2D([], [], color=INK2, linestyle="-"), Line2D([], [], color=INK2, linestyle="--")],
                 ["retx", "no retx"], fontsize=6.5, ncol=2, loc="best")
    top_legend(fig, ax[0])
    save(fig, out, "Exp3.pdf")


def exp4(res, out):
    d = os.path.join(res, "exp4_granularity")
    p, pg = os.path.join(d, "results.csv"), os.path.join(d, "results_gap.csv")
    R, G = read_csv(p), read_csv(pg)
    conds = []
    for r in R:
        if r["condition"] not in conds:
            conds.append(r["condition"])
    ccolor = {c: SLOTS[i] for i, c in enumerate(conds)}
    fig, ax = figure(4)
    for c in conds:
        fx = sorted((int(r["fixed_m"]), r) for r in R if r["condition"] == c and r["variant"] == "fixed")
        ms = [m for m, _ in fx]
        ax[0].plot(ms, [need(r, "j_obs", p) for _, r in fx], color=ccolor[c], marker="o", label=f"{c} measured")
        ax[0].plot(ms, [need(r, "j_pred", p) for _, r in fx], color=ccolor[c], linestyle="--", linewidth=1.2)
    ax[0].axvline(16, color=INK2, linewidth=0.8, linestyle=":")
    ax[0].set_yscale("log")
    ax[0].set_xlabel("m (Fixed-m; dashed: analytical a m + b/m)")
    ax[0].set_ylabel("Cost (ms)")
    ax[0].set_title("(a) Predicted vs measured partitioning cost", fontsize=9, loc="left")
    # (b) selected m per condition: Adaptive, Risk-Only, oracle.
    w = 0.27
    xs = range(len(conds))
    for j, (pol, col) in enumerate((("adaptive", "m_selected"), ("risk_only", "m_selected"))):
        rows = {r["condition"]: r for r in R if r["variant"] == pol}
        vals = [need(rows[c], col, p) for c in conds]
        errs = [ci95(need(rows[c], "std_" + col, p), int(rows[c]["runs"])) for c in conds]
        ax[1].bar([x + (j - 1) * w for x in xs], vals, w, yerr=errs, color=COLOR[pol], label=LABEL[pol],
                  edgecolor="white", capsize=2)
    grows = {(r["condition"], r["policy"]): r for r in G}
    ax[1].bar([x + w for x in xs], [float(grows[(c, "adaptive")]["oracle_m_mean"]) for c in conds], w,
              color=COLOR["oracle"], label="Empirical oracle", edgecolor="white")
    ax[1].set_xticks(list(xs))
    ax[1].set_xticklabels([c.replace("_", "\n") for c in conds], fontsize=7)
    ax[1].set_ylabel("Selected m")
    ax[1].set_title("(b) Selected granularity", fontsize=9, loc="left")
    bar_legend(ax[1], 3)
    for j, pol in enumerate(("adaptive", "risk_only")):
        vals = [float(grows[(c, pol)]["g_opt"]) for c in conds]
        errs = [ci95(float(grows[(c, pol)]["std_g_opt"]), int(grows[(c, pol)]["runs"])) for c in conds]
        ax[2].bar([x + (j - 0.5) * w for x in xs], vals, w, yerr=errs, color=COLOR[pol], label=LABEL[pol],
                  edgecolor="white", capsize=2)
    ax[2].set_xticks(list(xs))
    ax[2].set_xticklabels([c.replace("_", "\n") for c in conds], fontsize=7)
    ax[2].set_ylabel(r"$G^{\mathrm{opt}}$")
    ax[2].set_title("(c) Empirical optimality gap", fontsize=9, loc="left")
    bar_legend(ax[2], 2)
    for c in conds:
        fx = sorted((int(r["fixed_m"]), r) for r in R if r["condition"] == c and r["variant"] == "fixed")
        ax[3].plot([need(r, "c_cp", p) for _, r in fx],
                   [need(r, "plan_risk", p) * need(r, "c_rec", p) for _, r in fx],
                   color=ccolor[c], marker="o", label=c)
    ax[3].set_xscale("log")
    ax[3].set_yscale("log")
    ax[3].set_xlabel(r"Checkpoint cost $C^{cp}(m)$ (ms)")
    ax[3].set_ylabel(r"Risk $\cdot$ $C^{rec}(m)$ (ms)")
    ax[3].set_title("(d) Checkpoint-reconstruction trade-off (m = 1..20)", fontsize=8, loc="left")
    # Conditions share one colour across (a) and (d): one legend above the panels.
    from matplotlib.lines import Line2D
    top_legend(fig, ax[3], extra=((Line2D([], [], color=INK2, marker="o"), "measured (a)"),
                                  (Line2D([], [], color=INK2, linestyle="--"), "analytical (a)")))
    save(fig, out, "Exp4.pdf")


def exp5(res, out):
    d = os.path.join(res, "exp5_communication")
    pa, pb = os.path.join(d, "results_sensors.csv"), os.path.join(d, "results_recovery.csv")
    A, B = read_csv(pa), read_csv(pb)
    order = ["rmfr_nodmc", "fixed_dmc", "full_rmfr", "ref24_ppda", "ref37_ftws", "ref38_ftsec"]
    fig, ax = figure(4)
    draw(ax[0], series(A, pa, "b_total", "sensors", scale=1e-6), order, "Sensors (log scale)",
         "Bytes per epoch (MB)", "(a) Communication cost vs sensors", logx=True)
    fmid = sorted({float(r["failure_ratio"]) for r in B})[len({r["failure_ratio"] for r in B}) // 2]
    rows = {r["variant"]: r for r in B if float(r["failure_ratio"]) == fmid}
    bottoms = [0.0] * len(order)
    for i, (col, name) in enumerate((("b_data", r"$B_{data}$"), ("b_coord", r"$B_{coord}$"), ("b_rec", r"$B_{rec}$"))):
        vals = [need(rows[v], col, pb) / 1e6 for v in order]
        ax[1].bar([LABEL[v] for v in order], vals, bottom=bottoms, color=SLOTS[i], label=name, edgecolor="white", width=0.6)
        bottoms = [b + v for b, v in zip(bottoms, vals)]
    ax[1].set_ylabel("Bytes per epoch (MB)")
    ax[1].set_title(f"(b) Breakdown ({fmid:.0%} failed, 50 nodes)", fontsize=9, loc="left")
    bar_names(ax[1])
    bar_legend(ax[1], 3)
    draw(ax[2], series(B, pb, "b_rec", "failure_ratio", scale=1e-3), order, "Failure ratio", r"$B_{rec}$ per epoch (KB)",
         "(c) Recovery traffic vs failure ratio")
    # (d) Durable storage and registration overhead (tex 4380-4383): two
    # measures with different units, so two stacked axes, not a dual axis.
    spec = ax[3].get_subplotspec().subgridspec(2, 1, hspace=0.15)
    fig.delaxes(ax[3])
    d_top, d_bot = fig.add_subplot(spec[0]), fig.add_subplot(spec[1])
    draw(d_top, series(A, pa, "storage_bytes", "sensors", scale=1e-3), order, "", "Storage (KB)",
         "(d) Durable storage and registration overhead", logx=True)
    d_top.tick_params(labelbottom=False)
    draw(d_bot, series(A, pa, "registration_latency_ms", "sensors"), order, "Sensors (log scale)", "Registration (ms)", "",
         logx=True)
    for a_ in (d_top, d_bot):
        a_.yaxis.label.set_fontsize(6.5)
    fig.align_ylabels([d_top, d_bot])
    top_legend(fig, ax[0])
    save(fig, out, "Exp5.pdf")


def exp6(res, out):
    d = os.path.join(res, "exp6_completeness")
    p = os.path.join(d, "results.csv")
    R = read_csv(p)
    order = ["rmfr_nodmc", "fixed_dmc", "full_rmfr", "ref24_ppda", "ref37_ftws", "ref38_ftsec"]
    fig, ax = figure(4)
    draw(ax[0], series(R, p, "v_rec", "failure_ratio"), order, "Failure ratio", r"$V^{rec}$",
         "(a) Report completeness")
    draw(ax[1], series(R, p, "a_complete", "failure_ratio"), order, "Failure ratio", r"$A_{complete}$",
         "(b) Complete-result availability")
    for i, t in enumerate(("090", "095", "100")):
        s = series(R, p, "a_service_" + t, "failure_ratio")["full_rmfr"]
        xs, ys, es = zip(*s)
        ax[2].errorbar(xs, ys, yerr=es, color=SLOTS[i], marker=MARKERS[i], capsize=2,
                       label=rf"$\tau_{{app}}$ = {int(t) / 100:.2f}", markeredgecolor="white")
    ax[2].set_xlabel("Failure ratio")
    ax[2].set_ylabel(r"$A_{service}$ (Full RMFR)")
    ax[2].set_title("(c) Policy-dependent service availability", fontsize=9, loc="left")
    ax[2].legend()
    fmax = max(float(r["failure_ratio"]) for r in R)
    rows = {r["variant"]: r for r in R if float(r["failure_ratio"]) == fmax}
    parts = [("frac_complete", "Complete"), ("frac_partial_accepted_095", "Accepted partial"),
             ("frac_partial_rejected_095", "Rejected partial"), ("frac_uncommitted", "Uncommitted")]
    bottoms = [0.0] * len(order)
    for i, (col, name) in enumerate(parts):
        vals = [need(rows[v], col, p) for v in order]
        ax[3].bar([LABEL[v] for v in order], vals, bottom=bottoms, color=SLOTS[i], label=name, edgecolor="white", width=0.6)
        bottoms = [b + v for b, v in zip(bottoms, vals)]
    esum = max(need(r, "e_sum", p) for r in R)
    ax[3].set_ylabel("Fraction of domain-epochs")
    ax[3].set_title(rf"(d) Outcomes ({fmax:.0%} failed, $\tau_{{app}}$=0.95); max $E_{{sum}}$={esum:g}",
                    fontsize=7.5, loc="left")
    bar_names(ax[3])
    bar_legend(ax[3], 2)
    top_legend(fig, ax[0])
    save(fig, out, "Exp6.pdf")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--results", default="schemes/plosha_rmfr")
    ap.add_argument("--out", default="References/figures")
    ap.add_argument("--exp", type=int, nargs="*", default=[1, 2, 3, 4, 5, 6])
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    fns = {1: exp1, 2: exp2, 3: exp3, 4: exp4, 5: exp5, 6: exp6}
    try:
        for e in a.exp:
            fns[e](a.results, a.out)
    except DataError as ex:
        print(f"[plots] ERROR: {ex}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
