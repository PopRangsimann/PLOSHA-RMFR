#!/bin/bash
# T11: proves the verification tests are not false positives. Each fault below
# is planted into a scratch copy of the sources; the named test must then
# FAIL. A mutation that no longer applies (the code moved) is itself a
# failure, so this script cannot pass silently after a refactor.
set -uo pipefail

TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC_DIR="$(cd "$TESTS_DIR/.." && pwd)"
WORK="$(mktemp -d)"
trap 'rm -rf -- "$WORK"' EXIT

FAILURES=0
PASS() { echo "  pass: $1"; }
FAIL() { echo "  FAIL: $1" >&2; FAILURES=$((FAILURES + 1)); }

# name | file | perl substitution | test binary
MUTATIONS=(
"m* ties toward larger m|phases.cpp|s/partitionObjective\(hi, a, b\) < partitionObjective\(lo, a, b\)/partitionObjective(hi, a, b) <= partitionObjective(lo, a, b)/|test_equations"
"Risk drops the capacity term|phases.cpp|s/w\.eta1 \* \(1\.0 - cap\)/w.eta1 * cap/|test_equations"
"FE ignores reliability|phases.cpp|s/h\.W \* h\.Q \* \(1\.0 - h\.Rel\)/h.W * h.Q/|test_equations"
"AFLTO D has wrong sign for tau_v|phases.cpp|s/\{1, -1, -1, -1, -1, 1\}/{-1, -1, -1, -1, -1, 1}/|test_equations"
"AFLTO deadband removed|phases.cpp|s/\(std::fabs\(r\.error\) <= p\.epsilon\) \? 0\.0 : r\.error/r.error/|test_equations"
"projection skips ordering|phases.cpp|s/bool feasible = y\[0\] <= y\[1\] \+ tol && y\[1\] <= y\[2\] \+ tol;/bool feasible = true;/|test_equations"
"emergency failover obeys cooldown|phases.cpp|s/return rc\.f < b_fail && t < deadline;/return rc.f < b_fail \&\& t < deadline \&\& (t - rc.t_last >= 5.0);/|test_equations"
"Rel update credits an outage|phases.cpp|s/const double y = outage \? 0\.0/const double y = outage ? 1.0/|test_equations"
"Paillier reuses one blinding subset|crypto.cpp|s/used\.insert\(idx % P\);/used.insert(static_cast<uint32_t>(used.size()));/|test_crypto"
"AEAD ignores the AAD on decrypt|crypto.cpp|s/if \(!aad\.empty\(\)\) ok &= EVP_DecryptUpdate/if (false) ok &= EVP_DecryptUpdate/|test_crypto"
"burst truncated to an integer multiplier|engine.cpp|s/if \(cfg\.burst_from_epoch >= 0 && e >= cfg\.burst_from_epoch\) r \*= cfg\.burst_multiplier;/if (cfg.burst_from_epoch >= 0 \&\& e >= cfg.burst_from_epoch) r *= static_cast<int>(cfg.burst_multiplier);/|test_engine"
"DMC flag ignored|engine.cpp|s/if \(cfg\.dmc\) \{\n            for \(int k = 0; k < de\.m; \+\+k\) \{/if (true) {\n            for (int k = 0; k < de.m; ++k) {/|test_engine"
"retransmission flag ignored|engine.cpp|s/if \(!cfg\.retransmission\) return;/if (false) return;/|test_engine"
"duplicate report included twice|engine.cpp|s/if \(L\.included\[idx\]\) \{\n                audit\.duplicates_rejected\+\+;\n                return \{\};\n            \}//|test_engine"
"ground truth off by one|engine.cpp|s/if \(inR\[idx\]\) truth \+= de\.rep\[idx\]\.d;/if (inR[idx]) truth += de.rep[idx].d + 1;/|test_engine"
"Exp3 failures not at mid-epoch|experiments.cpp|s/p\.cfg\.failure_fraction = 0\.5;\n                    p\.labels = \{\{\"scenario\", \"A\"\}, \{\"variant\", v\.name\}, \{\"retransmission\"/p.cfg.failure_fraction = 0.4;\n                    p.labels = {{\"scenario\", \"A\"}, {\"variant\", v.name}, {\"retransmission\"/|test_engine"
"Exp2 burst at epoch 11|experiments.cpp|s/std::min\(12, o\.epochs - 1\)/std::min(11, o.epochs - 1)/|test_engine"
"Exp1 Fixed-DMC without DMC|experiments.cpp|s/\{\"fixed_dmc\", SlotPolicy::Fixed, FIXED_M, true\},\n    \{\"full_plosha\"/{\"fixed_dmc\", SlotPolicy::Fixed, FIXED_M, false},\n    {\"full_plosha\"/|test_engine"
)

echo "========================================"
echo "  T11: planted faults must be detected"
echo "========================================"
for entry in "${MUTATIONS[@]}"; do
    IFS='|' read -r name file subst test <<< "$entry"
    rm -rf -- "$WORK/src"
    mkdir -p "$WORK/src/tests"
    cp "$SRC_DIR"/*.cpp "$SRC_DIR"/*.hpp "$WORK/src/"
    cp "$TESTS_DIR"/*.cpp "$TESTS_DIR"/*.hpp "$TESTS_DIR/Makefile" "$WORK/src/tests/"
    before=$(md5sum "$WORK/src/$file" | cut -d' ' -f1)
    perl -0pi -e "$subst" "$WORK/src/$file"
    after=$(md5sum "$WORK/src/$file" | cut -d' ' -f1)
    if [ "$before" = "$after" ]; then
        FAIL "mutation did not apply: $name"
        continue
    fi
    if ! (cd "$WORK/src/tests" && make -s "$test" >/dev/null 2>"$WORK/build.log"); then
        FAIL "mutated build failed (fault must compile): $name"
        cat "$WORK/build.log" >&2
        continue
    fi
    # Tests read the dataset relative to the real tests directory.
    if (cd "$TESTS_DIR" && "$WORK/src/tests/$test" >"$WORK/run.log" 2>&1); then
        FAIL "$test PASSED with planted fault: $name"
    else
        PASS "$test detects: $name ($(grep -c 'FAIL \[' "$WORK/run.log") assertion(s) failed)"
    fi
done

echo ""
if [ "$FAILURES" -eq 0 ]; then echo "ALL PASSED"; exit 0; fi
echo "FAIL - $FAILURES failure(s)"; exit 1
