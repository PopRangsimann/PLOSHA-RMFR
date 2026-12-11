#!/bin/bash
# T11: proves the verification tests are not false positives. Each fault below
# is planted into a scratch copy of the sources; the named test must then
# FAIL through the named assertion (exit status 1 and a "FAIL [" line that
# contains the expected text). A crash, a different assertion, or a mutation
# that no longer applies (the code moved) is itself a failure, so this script
# cannot pass silently after a refactor.
set -uo pipefail

TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC_DIR="$(cd "$TESTS_DIR/.." && pwd)"
WORK="$(mktemp -d)"
trap 'rm -rf -- "$WORK"' EXIT

FAILURES=0
PASS() { echo "  pass: $1"; }
FAIL() { echo "  FAIL: $1" >&2; FAILURES=$((FAILURES + 1)); }

# name | file | perl substitution | test binary | text of the assertion that must fail
MUTATIONS=(
"m* ties toward larger m|phases.cpp|s/partitionObjective\(hi, a, b\) < partitionObjective\(lo, a, b\)/partitionObjective(hi, a, b) <= partitionObjective(lo, a, b)/|test_equations|tie resolved toward smaller m"
"Risk drops the capacity term|phases.cpp|s/w\.eta1 \* \(1\.0 - cap\)/w.eta1 * cap/|test_equations|Risk (|"
"FE ignores reliability|phases.cpp|s/h\.W \* h\.Q \* \(1\.0 - h\.Rel\)/h.W * h.Q/|test_equations|FE (|"
"AFLTO D has wrong sign for tau_v|phases.cpp|s/\{1, -1, -1, -1, -1, 1\}/{-1, -1, -1, -1, -1, 1}/|test_equations|moves by D mu e (interior)"
"AFLTO deadband removed|phases.cpp|s/\(std::fabs\(r\.error\) <= p\.epsilon\) \? 0\.0 : r\.error/r.error/|test_equations|deadband zeroes small errors"
"projection skips ordering|phases.cpp|s/bool feasible = y\[0\] <= y\[1\] \+ tol && y\[1\] <= y\[2\] \+ tol;/bool feasible = true;/|test_equations|no sampled feasible point is closer than the projection"
"emergency failover obeys cooldown|phases.cpp|s/return rc\.f < b_fail && t < deadline;/return rc.f < b_fail \&\& t < deadline \&\& (t - rc.t_last >= 5.0);/|test_equations|emergency bypasses cooldown and active flag"
"Rel update credits an outage|phases.cpp|s/const double y = outage \? 0\.0/const double y = outage ? 1.0/|test_equations|outage -> Y = 0"
"Paillier reuses one blinding subset|crypto.cpp|s/used\.insert\(idx % P\);/used.insert(static_cast<uint32_t>(used.size()));/|test_crypto|encryptions of 42 are pairwise distinct"
"AEAD ignores the AAD on decrypt|crypto.cpp|s/if \(!aad\.empty\(\)\) ok &= EVP_DecryptUpdate/if (false) ok &= EVP_DecryptUpdate/|test_crypto|decrypts with the right key, nonce, AAD"
"burst truncated to an integer multiplier|engine.cpp|s/if \(cfg\.burst_from_epoch >= 0 && e >= cfg\.burst_from_epoch\) r \*= cfg\.burst_multiplier;/if (cfg.burst_from_epoch >= 0 \&\& e >= cfg.burst_from_epoch) r *= static_cast<int>(cfg.burst_multiplier);/|test_engine|burst x1.5 gives 3 reports per sensor"
"DMC flag ignored|engine.cpp|s/if \(cfg\.dmc\) \{\n            for \(int k = 0; k < de\.m; \+\+k\) \{/if (true) {\n            for (int k = 0; k < de.m; ++k) {/|test_engine|G_reuse = 0 without DMC"
"retransmission flag ignored|engine.cpp|s/if \(!retransOn\(\)\) return;/if (false) return;/|test_engine|recovery target missed every time"
"duplicate report included twice|engine.cpp|s/if \(L\.included\[idx\]\) \{\n                audit\.duplicates_rejected\+\+;\n                return \{\};\n            \}//|test_engine|all reports recovered (retransmission on)"
"ground truth off by one|engine.cpp|s/if \(inR\[idx\]\) truth \+= de\.rep\[idx\]\.d;/if (inR[idx]) truth += de.rep[idx].d + 1;/|test_engine|E_sum = 0 for all aggregates"
"Exp3 failures not at mid-epoch|experiments.cpp|s/p\.cfg\.failure_fraction = 0\.5;\n                    p\.labels = \{\{\"scenario\", \"A\"\}, \{\"variant\", v\.name\}, \{\"retransmission\"/p.cfg.failure_fraction = 0.4;\n                    p.labels = {{\"scenario\", \"A\"}, {\"variant\", v.name}, {\"retransmission\"/|test_engine|Exp3 A 5000/50 at mid-epoch"
"Exp2 burst at epoch 11|experiments.cpp|s/std::min\(12, o\.epochs - 1\)/std::min(11, o.epochs - 1)/|test_engine|Exp2 50% burst from epoch 12"
"Exp1 Fixed-DMC without DMC|experiments.cpp|s/\{\"fixed_dmc\", SlotPolicy::Fixed, FIXED_M, true\},\n    \{\"full_plosha\"/{\"fixed_dmc\", SlotPolicy::Fixed, FIXED_M, false},\n    {\"full_plosha\"/|test_engine|Exp1 fixed_dmc DMC flag"
"clock reads live CPU time|engine.cpp|s/return t_model->ms\(threadOps\(\) - o0\);/return t_model->ms(threadOps() - o0) * (1.0 + 1e-3 * std::fmod(threadCpuMs(), 1.0));/|test_engine|every epoch metric bit-identical"
"route-update race: in-flight reports not resent|engine.cpp|s/const double arrival = now \+ NET_KRM_S;/const double arrival = now;/|test_engine|every report lost at a crashed writer was resent"
"owner outages not classified|engine.cpp|s/f\.owner = de\.owner == j;/f.owner = false;/|test_engine|owner outages recorded"
"rejections at reassigned slots counted as unexplained|engine.cpp|s/if \(!de\.writer_changed\[r\.k\] && !lost_state\)/if (!lost_state)/|test_engine|every rejected report is at a restarted node or a reassigned slot"
"calibration reader accepts invalid costs|engine.cpp|s/    if \(!c\.model\.valid\(\)\) throw std::runtime_error\(.calibration: invalid cost model.\);\n//|test_engine|zero primitive cost is rejected"
"oracle costs each m with its own run's Risk|experiments.cpp|s/const double j = f\.c_cp \+ policy\.risk \* f\.c_rec;/const double j = f.c_cp + f.risk * f.c_rec;/|test_engine|oracle picks argmin over m in [1, 16] with the policy's Risk"
"Ref24 resends from a sensor buffer it does not have|engine.cpp|s/bool retransOn\(\) const \{ return cfg\.retransmission && cfg\.recovery != Recovery::Ref24; \}/bool retransOn() const { return cfg.retransmission; }/|test_engine|Ref24 loses the crashed edge's reports even with retransmission on"
"Ref37 failover ignores the replica copies|engine.cpp|s/const bool replica = cfg\.recovery == Recovery::Ref37 && cand == de\.backup;/const bool replica = false;/|test_engine|Ref37 re-includes replicated reports without sensor traffic"
"Ref38 standby not used on failover|engine.cpp|s/if \(mode == RecoveryMode::Failover && de\.backup >= 0 && de\.backup != own &&/if (mode == RecoveryMode::Failover \&\& de.backup < -1 \&\& de.backup != own \&\&/|test_engine|Ref38 fails over to the standby"
"crash resend limited to the transferred slots|engine.cpp|s/const std::set<int> moved\(slots\.begin\(\), slots\.end\(\)\);\n(\s+)for \(int k = 0; k < de\.m; \+\+k\)/const std::set<int> moved(slots.begin(), slots.end());\n\$1for (int k : slots)/|test_engine|stale delegated route"
"calibration reader accepts load_threads 0|engine.cpp|s/if \(!\(lt >= 1 && /if (!(lt >= 0 \&\& /|test_engine|load_threads = 0 is rejected"
"Ref22 never federates|engine.cpp|s/if \(cfg\.scheduler == Scheduler::Ref22 && \+\+assess_rounds % DQN_FED_PERIOD == 0\) federatedAverage\(\);//|test_engine|Ref22 federated averaging traffic measured"

)

echo "========================================"
echo "  T11: planted faults must be detected"
echo "========================================"
RAN=0
for entry in "${MUTATIONS[@]}"; do
    IFS='|' read -r name file subst test expect <<< "$entry"
    if [ -n "${PLANTED_ONLY:-}" ] && [ "$name" != "$PLANTED_ONLY" ]; then continue; fi
    RAN=$((RAN + 1))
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
    (cd "$TESTS_DIR" && "$WORK/src/tests/$test" >"$WORK/run.log" 2>&1)
    status=$?
    if [ "$status" -eq 0 ]; then
        FAIL "$test PASSED with planted fault: $name"
    elif [ "$status" -ne 1 ]; then
        FAIL "$test crashed (exit $status) instead of failing an assertion: $name"
        tail -5 "$WORK/run.log" >&2
    elif [ -z "$expect" ]; then
        FAIL "no expected assertion listed for: $name"
    elif ! grep -F 'FAIL [' "$WORK/run.log" | grep -qF -- "$expect"; then
        FAIL "$test failed, but not through \"$expect\": $name"
        grep -F 'FAIL [' "$WORK/run.log" | head -3 >&2
    else
        PASS "$test detects: $name (\"$expect\"; $(grep -c 'FAIL \[' "$WORK/run.log") assertion(s) failed)"
    fi
done

if [ "$RAN" -eq 0 ]; then FAIL "no mutation ran (PLANTED_ONLY='${PLANTED_ONLY:-}' matched nothing)"; fi
echo ""
echo "  $RAN mutation(s) run"
if [ "$FAILURES" -eq 0 ]; then echo "ALL PASSED"; exit 0; fi
echo "FAIL - $FAILURES failure(s)"; exit 1
