"""
Hard-check that code experiment numbering matches paper (Exp1-Exp6).
Run from the PLOSHA root: python3 test_exp_numbering.py
"""
import re, sys
from pathlib import Path

ROOT = Path(__file__).parent
CPP  = ROOT / 'schemes/plosha_rmfr/src/des_engine.cpp'
HPP  = ROOT / 'schemes/plosha_rmfr/src/des_engine.hpp'
PY   = ROOT / 'plots/generate_plots.py'

EXPECTED_FNS = {f'runExp{i}_' for i in range(1, 7)}
REMOVED_FNS  = {'runExp3_WorkloadIntensity', 'runExp10_Heterogeneity'}
EXPECTED_DIRS = {f'exp{i}_' for i in range(1, 7)}  # exp1_ … exp6_

failures = []

def check(cond, msg):
    if not cond:
        failures.append(msg)

cpp = CPP.read_text()
hpp = HPP.read_text()
py  = PY.read_text()

# 1. Each expected function exists as a definition in des_engine.cpp
for fn in EXPECTED_FNS:
    check(fn in cpp, f"MISSING function prefix {fn!r} in des_engine.cpp")

# 2. Removed functions must not appear anywhere in cpp or hpp
for fn in REMOVED_FNS:
    check(fn not in cpp, f"REMOVED function {fn!r} still in des_engine.cpp")
    check(fn not in hpp, f"REMOVED function {fn!r} still in des_engine.hpp")

# 3. switch cases in runAll cover exactly {1..6} and nothing else
# Find the runAll function body
all_body_m = re.search(r'void DESEngine::runAll\b.*?\n(.*?)^}', cpp, re.DOTALL | re.MULTILINE)
assert all_body_m, "runAll not found"
all_body = all_body_m.group(1)
all_cases = set(int(m) for m in re.findall(r'\bcase\s+(\d+)\s*:', all_body))
check(all_cases == {1,2,3,4,5,6},
      f"runAll switch cases {all_cases} != {{1..6}}")

# 4. switch cases in runExperiment cover exactly {1..6}
exp_body_m = re.search(r'void DESEngine::runExperiment\b.*?\n(.*?)^}', cpp, re.DOTALL | re.MULTILINE)
assert exp_body_m, "runExperiment not found"
exp_body = exp_body_m.group(1)
exp_cases = set(int(m) for m in re.findall(r'\bcase\s+(\d+)\s*:', exp_body))
check(exp_cases == {1,2,3,4,5,6},
      f"runExperiment switch cases {exp_cases} != {{1..6}}")

# 5. generate_plots.py references exp1..exp6 dirs and NOT exp7..exp10
for d in EXPECTED_DIRS:
    check(d in py, f"generate_plots.py missing dir prefix {d!r}")
for bad in ('exp7_', 'exp8_', 'exp9_', 'exp10_', 'graph7', 'heterogeneity'):
    check(bad not in py, f"generate_plots.py still references {bad!r}")

# 6. No "Experiment N" print where N > 6 (stale labels)
stale = re.findall(r'Experiment (\d+)', cpp)
bad_nums = [n for n in stale if int(n) > 6]
check(not bad_nums, f"Stale experiment numbers in des_engine.cpp: {bad_nums}")

if failures:
    print("FAIL")
    for f in failures:
        print(f"  ✗ {f}")
    sys.exit(1)
else:
    print(f"PASS — {6} experiments, Exp1-Exp6 only, no dead functions")

# 7. recovery_frequency must be double (not int) in EpochMetrics
hpp_metrics = (ROOT / 'schemes/plosha_rmfr/src/metrics.hpp').read_text()
check('double recovery_frequency' in hpp_metrics,
      "EpochMetrics::recovery_frequency must be double (was int — caused zero output)")

# 8. commitRun must NOT use static_cast<int> on recovery_frequency
cpp_metrics = (ROOT / 'schemes/plosha_rmfr/src/metrics.cpp').read_text()
check('static_cast<int>(m.recovery_frequency' not in cpp_metrics,
      "commitRun still has int-truncation cast on recovery_frequency")

# 9. writeEpochRecordsFile must fall back to run_means_ when epoch_records_ empty
fn_body = cpp_metrics[cpp_metrics.index('writeEpochRecordsFile(const std::string'):]
check('run_means_' in fn_body[:fn_body.index('\n}\n')],
      "writeEpochRecordsFile does not fall back to run_means_")

if failures:
    print("FAIL")
    for f in failures:
        print(f"  ✗ {f}")
    sys.exit(1)
else:
    print(f"PASS — {6} experiments, Exp1-Exp6 only, no dead functions")
