// T3: Recovery mode decision covers every operating region
//
// Claim (paper Phase IV, Eq. 28):
//   Every combination of (completeness_flag, RU, reliability) maps to exactly
//   one of {Normal, Delegation, MicroRecovery, Failover}.
//   No input combination should produce an undefined or wrong mode.
//
// Reviewer 2 Major #2 identified one gap:
//   completeness_flag=true, tau_2 <= RU < tau_3, reliability > tau_f
//   → old Python code fell through to Normal (wrong).
//   → C++ must return Delegation.

#include "../rmfr.hpp"
#include "../config.hpp"
#include "assert.hpp"

using namespace plosha;

static const char* modeName(RecoveryMode m) {
    switch (m) {
        case RecoveryMode::Normal:        return "Normal";
        case RecoveryMode::Delegation:    return "Delegation";
        case RecoveryMode::MicroRecovery: return "MicroRecovery";
        case RecoveryMode::Failover:      return "Failover";
    }
    return "Unknown";
}

// Helper: assert mode and print clearly on failure
static void checkMode(RMFREngine& rmfr,
                      bool complete, double RU, double rel,
                      RecoveryMode expected,
                      const char* scenario) {
    RecoveryMode got = rmfr.determineRecoveryMode(
        complete, RU, rel,
        TAU_1_INIT, TAU_3_INIT, TAU_F_INIT);
    if (got != expected) {
        std::cerr << "  FAIL: " << scenario << "\n"
                  << "        complete=" << complete << " RU=" << RU
                  << " rel=" << rel << "\n"
                  << "        expected=" << modeName(expected)
                  << " got=" << modeName(got) << "\n";
        _test_failures++;
    } else {
        std::cout << "  pass: " << scenario << "\n";
    }
}

int main() {
    RMFREngine rmfr;

    // thresholds for reference:
    //   tau_1=0.3, tau_2=0.5, tau_3=0.7, tau_f=0.2
    const double t1 = TAU_1_INIT, t2 = TAU_2_INIT, t3 = TAU_3_INIT, tf = TAU_F_INIT;
    const double above_tf = tf + 0.1;  // 0.3 — reliability above floor
    const double below_tf = tf - 0.1;  // 0.1 — reliability below floor (failover)

    TEST_SECTION("Complete aggregation branch (Phi=0, completeness_flag=true)");
    {
        // Normal: RU below delegation threshold
        checkMode(rmfr, true,  t1 - 0.1,              above_tf, RecoveryMode::Normal,
                  "complete, RU < tau_1, rel > tau_f → Normal");

        // Delegation: RU in [tau_1, tau_2)
        checkMode(rmfr, true,  t1 + 0.05,             above_tf, RecoveryMode::Delegation,
                  "complete, tau_1 <= RU < tau_2, rel > tau_f → Delegation");

        // THE PREVIOUSLY-UNDEFINED GAP: RU in [tau_2, tau_3)
        // This is the exact case Reviewer 2 flagged. Must be Delegation, not Normal.
        checkMode(rmfr, true,  (t2 + t3) / 2.0,       above_tf, RecoveryMode::Delegation,
                  "complete, tau_2 <= RU < tau_3 (the gap), rel > tau_f → Delegation (not Normal)");

        // Exact boundary: RU == tau_2
        checkMode(rmfr, true,  t2,                    above_tf, RecoveryMode::Delegation,
                  "complete, RU == tau_2 (boundary), rel > tau_f → Delegation");

        // Failover via high RU
        checkMode(rmfr, true,  t3 + 0.1,              above_tf, RecoveryMode::Failover,
                  "complete, RU >= tau_3, rel > tau_f → Failover");

        // Exact boundary: RU == tau_3
        checkMode(rmfr, true,  t3,                    above_tf, RecoveryMode::Failover,
                  "complete, RU == tau_3 (boundary) → Failover");

        // Failover via low reliability (regardless of RU)
        checkMode(rmfr, true,  t1 - 0.1,              below_tf, RecoveryMode::Failover,
                  "complete, low RU, rel <= tau_f → Failover");

        checkMode(rmfr, true,  (t1 + t2) / 2.0,       below_tf, RecoveryMode::Failover,
                  "complete, mid RU, rel <= tau_f → Failover (reliability overrides)");
    }

    TEST_SECTION("Incomplete aggregation branch (Phi=1, completeness_flag=false)");
    {
        // MicroRecovery: incomplete and RU below failover threshold
        checkMode(rmfr, false, t1 - 0.1,              above_tf, RecoveryMode::MicroRecovery,
                  "incomplete, RU < tau_1, rel > tau_f → MicroRecovery");

        checkMode(rmfr, false, (t2 + t3) / 2.0,       above_tf, RecoveryMode::MicroRecovery,
                  "incomplete, tau_2 <= RU < tau_3, rel > tau_f → MicroRecovery");

        // Failover via high RU
        checkMode(rmfr, false, t3 + 0.1,              above_tf, RecoveryMode::Failover,
                  "incomplete, RU >= tau_3, rel > tau_f → Failover");

        // Failover via low reliability
        checkMode(rmfr, false, t1 - 0.1,              below_tf, RecoveryMode::Failover,
                  "incomplete, low RU, rel <= tau_f → Failover");

        // Exact boundary: RU == tau_3
        checkMode(rmfr, false, t3,                    above_tf, RecoveryMode::Failover,
                  "incomplete, RU == tau_3 (boundary) → Failover");
    }

    TEST_SECTION("Extreme inputs: RU=0.0 and RU=1.0");
    {
        checkMode(rmfr, true,  0.0, above_tf, RecoveryMode::Normal,
                  "complete, RU=0.0 → Normal");
        checkMode(rmfr, true,  1.0, above_tf, RecoveryMode::Failover,
                  "complete, RU=1.0 → Failover");
        checkMode(rmfr, false, 0.0, above_tf, RecoveryMode::MicroRecovery,
                  "incomplete, RU=0.0 → MicroRecovery");
        checkMode(rmfr, false, 1.0, above_tf, RecoveryMode::Failover,
                  "incomplete, RU=1.0 → Failover");
    }

    TEST_RESULT();
}
