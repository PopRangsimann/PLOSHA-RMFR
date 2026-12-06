// T2: Threshold direction under AFLTO
//
// Claim (paper Phase V, Eq. 48-50):
//   "As error increases, thresholds become more sensitive (lower),
//    triggering earlier intervention."
//   "When conditions improve, thresholds gradually relax (rise)."
//
// Hard check: feed known inputs, assert direction and ordering hold exactly.

#include "../aflto.hpp"
#include "../config.hpp"
#include "assert.hpp"

using namespace plosha;

int main() {
    AFLTOEngine aflto;
    CryptoWrapper crypto;  // keys generated lazily; not needed for threshold path

    // -------------------------------------------------------------------------
    // Case A: degraded system → error > 0 → thresholds must DECREASE
    //
    // completeness=0, reliability=0.1, RU=0.9
    // score  = 0.5*0 + 0.5*0.1 = 0.05
    // history (from 0): 0.8*0 + 0.2*0.05 = 0.01
    // fused:  0.6*0.01 + 0.4*0.05 = 0.026
    // error:  (1/3)*(0.95-0.026) + (1/3)*0.9 + (1/3)*(1-0.1) ≈ +0.908
    // delta = MU_LEARNING * 0.908 = 0.05 * 0.908 = 0.0454
    // tau -= delta  →  tau_1: 0.3→0.255, tau_2: 0.5→0.455, tau_3: 0.7→0.655
    // -------------------------------------------------------------------------
    TEST_SECTION("Degraded system: thresholds decrease");
    {
        FeedbackState fb;

        FeedbackState out = aflto.processFeedback(
            crypto, fb,
            /*completeness_V=*/0.0,
            /*reliability=*/0.1,
            /*recovery_urgency=*/0.9,
            /*aflto_enabled=*/true
        );

        ASSERT(out.error > 0.0, "error is positive for degraded system");
        ASSERT_LT(out.thresholds.tau_1, TAU_1_INIT, "tau_1 decreased under degraded conditions");
        ASSERT_LT(out.thresholds.tau_2, TAU_2_INIT, "tau_2 decreased under degraded conditions");
        ASSERT_LT(out.thresholds.tau_3, TAU_3_INIT, "tau_3 decreased under degraded conditions");

        // Ordering must be preserved
        ASSERT_LT(out.thresholds.tau_1, out.thresholds.tau_2, "tau_1 < tau_2 preserved");
        ASSERT_LT(out.thresholds.tau_2, out.thresholds.tau_3, "tau_2 < tau_3 preserved");
    }

    // -------------------------------------------------------------------------
    // Case B: healthy system (high history) → error < 0 → thresholds must INCREASE
    //
    // Pre-set history=1.0 so fused_score > SCORE_TARGET (0.95)
    // completeness=1, reliability=1, RU=0
    // score  = 1.0
    // history: 0.8*1.0 + 0.2*1.0 = 1.0
    // fused:  0.6*1.0 + 0.4*1.0 = 1.0
    // error:  (1/3)*(0.95-1.0) + 0 + 0 = -0.0167
    // delta = 0.05 * -0.0167 = -0.000833
    // tau -= delta  →  tau_x += 0.000833  (all increase)
    // -------------------------------------------------------------------------
    TEST_SECTION("Healthy system: thresholds increase (relax)");
    {
        FeedbackState fb;
        fb.history = 1.0;  // pre-load: system has been performing perfectly

        FeedbackState out = aflto.processFeedback(
            crypto, fb,
            /*completeness_V=*/1.0,
            /*reliability=*/1.0,
            /*recovery_urgency=*/0.0,
            /*aflto_enabled=*/true
        );

        ASSERT(out.error < 0.0, "error is negative for healthy system (fused_score > S_target)");
        ASSERT_GT(out.thresholds.tau_1, TAU_1_INIT, "tau_1 relaxed (increased) under healthy conditions");
        ASSERT_GT(out.thresholds.tau_2, TAU_2_INIT, "tau_2 relaxed under healthy conditions");
        ASSERT_GT(out.thresholds.tau_3, TAU_3_INIT, "tau_3 relaxed under healthy conditions");

        ASSERT_LT(out.thresholds.tau_1, out.thresholds.tau_2, "tau_1 < tau_2 preserved after relax");
        ASSERT_LT(out.thresholds.tau_2, out.thresholds.tau_3, "tau_2 < tau_3 preserved after relax");
    }

    // -------------------------------------------------------------------------
    // Case C: AFLTO disabled → thresholds must NOT change regardless of inputs
    // -------------------------------------------------------------------------
    TEST_SECTION("AFLTO disabled: thresholds frozen");
    {
        FeedbackState fb;

        FeedbackState out = aflto.processFeedback(
            crypto, fb, 0.0, 0.1, 0.9, /*aflto_enabled=*/false);

        ASSERT_NEAR(out.thresholds.tau_1, TAU_1_INIT, 1e-9, "tau_1 unchanged when AFLTO disabled");
        ASSERT_NEAR(out.thresholds.tau_2, TAU_2_INIT, 1e-9, "tau_2 unchanged when AFLTO disabled");
        ASSERT_NEAR(out.thresholds.tau_3, TAU_3_INIT, 1e-9, "tau_3 unchanged when AFLTO disabled");
    }

    // -------------------------------------------------------------------------
    // Case D: 100 consecutive degraded epochs → thresholds stay in [0,1]
    //         and ordering holds throughout (Theorem 8: boundedness)
    // -------------------------------------------------------------------------
    TEST_SECTION("Thresholds bounded in [0,1] after 100 degraded epochs");
    {
        FeedbackState fb;
        for (int i = 0; i < 100; ++i) {
            fb = aflto.processFeedback(crypto, fb, 0.0, 0.0, 1.0, true);
        }
        ASSERT(fb.thresholds.tau_1 >= 0.0, "tau_1 >= 0 after extreme degradation");
        ASSERT(fb.thresholds.tau_1 <= 1.0, "tau_1 <= 1 after extreme degradation");
        ASSERT(fb.thresholds.tau_2 >= 0.0, "tau_2 >= 0");
        ASSERT(fb.thresholds.tau_2 <= 1.0, "tau_2 <= 1");
        ASSERT(fb.thresholds.tau_3 >= 0.0, "tau_3 >= 0");
        ASSERT(fb.thresholds.tau_3 <= 1.0, "tau_3 <= 1");
        ASSERT_LT(fb.thresholds.tau_1, fb.thresholds.tau_2, "tau_1 < tau_2 after 100 degraded epochs");
        ASSERT_LT(fb.thresholds.tau_2, fb.thresholds.tau_3, "tau_2 < tau_3 after 100 degraded epochs");
    }

    TEST_RESULT();
}
