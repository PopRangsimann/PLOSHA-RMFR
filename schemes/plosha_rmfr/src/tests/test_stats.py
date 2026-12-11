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


print("\n[Statistical analysis (tex 3895-3911)]")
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

if failures:
    print(f"\nFAIL ({failures} assertion(s))", file=sys.stderr)
    sys.exit(1)
print("\nPASS")
