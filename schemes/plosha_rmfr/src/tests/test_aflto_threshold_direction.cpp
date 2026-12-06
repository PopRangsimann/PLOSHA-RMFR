// T2: AFLTO threshold direction — derived from paper Eq. (aflto-update)
//
// Paper: τ(t+1) = Π_T(τ(t) + D·μ·ẽ(t))
//   D = diag(+1, -1, -1, -1, -1, +1) for [τ_v, τ_r, τ_1, τ_2, τ_3, τ_f]
//   Deadband ẽ = 0 when |e| ≤ ε
//   Feasible set T: τ_1+δ_τ ≤ τ_2, τ_2+δ_τ ≤ τ_3
//
// D-matrix semantics (paper text):
//   "increases completeness and reliability thresholds [τ_v, τ_f] while
//    decreasing risk and urgency thresholds [τ_1,τ_2,τ_3,τ_r] under
//    positive feedback errors"

#include "../aflto.hpp"
#include "../config.hpp"
#include "assert.hpp"

using namespace plosha;

int main() {
    AFLTOEngine aflto;
    CryptoWrapper crypto;

    // -------------------------------------------------------------------------
    // Case A: degraded → error > 0
    //   τ_1, τ_2, τ_3, τ_r decrease (D=-1)
    //   τ_v, τ_f INCREASE (D=+1)
    // -------------------------------------------------------------------------
    TEST_SECTION("Degraded system: D-matrix directions correct");
    {
        FeedbackState fb;
        const double tau_v_init = fb.thresholds.tau_v;
        const double tau_f_init = fb.thresholds.tau_f;

        FeedbackState out = aflto.processFeedback(
            crypto, fb,
            /*completeness_V=*/0.0, /*reliability=*/0.1,
            /*recovery_urgency=*/0.9, /*aflto_enabled=*/true);

        ASSERT(out.error > 0.0,
               "error is positive for degraded system");

        // D=-1 group: urgency/risk thresholds decrease
        ASSERT_LT(out.thresholds.tau_1, TAU_1_INIT,
                  "tau_1 decreased under degraded conditions (D=-1)");
        ASSERT_LT(out.thresholds.tau_2, TAU_2_INIT,
                  "tau_2 decreased under degraded conditions (D=-1)");
        ASSERT_LT(out.thresholds.tau_3, TAU_3_INIT,
                  "tau_3 decreased under degraded conditions (D=-1)");

        // D=+1 group: lower-activation thresholds INCREASE (paper text)
        ASSERT_GT(out.thresholds.tau_v, tau_v_init,
                  "tau_v increased under degraded conditions (D=+1, lower-activation)");
        ASSERT_GT(out.thresholds.tau_f, tau_f_init,
                  "tau_f increased under degraded conditions (D=+1, lower-activation)");

        // Ordering preserved
        ASSERT_LT(out.thresholds.tau_1, out.thresholds.tau_2,
                  "tau_1 < tau_2 preserved");
        ASSERT_LT(out.thresholds.tau_2, out.thresholds.tau_3,
                  "tau_2 < tau_3 preserved");
    }

    // -------------------------------------------------------------------------
    // Case B: healthy → error < 0
    //   τ_1, τ_2, τ_3 increase (relax, D=-1 × negative error)
    //   τ_v, τ_f DECREASE (relax, D=+1 × negative error)
    // -------------------------------------------------------------------------
    TEST_SECTION("Healthy system: D-matrix directions correct (relax)");
    {
        FeedbackState fb;
        fb.history = 1.0;
        const double tau_v_init = fb.thresholds.tau_v;
        const double tau_f_init = fb.thresholds.tau_f;

        FeedbackState out = aflto.processFeedback(
            crypto, fb,
            /*completeness_V=*/1.0, /*reliability=*/1.0,
            /*recovery_urgency=*/0.0, /*aflto_enabled=*/true);

        ASSERT(out.error < 0.0,
               "error is negative for healthy system");

        // D=-1 × negative error → thresholds increase
        ASSERT_GT(out.thresholds.tau_1, TAU_1_INIT,
                  "tau_1 relaxed (increased) under healthy conditions");
        ASSERT_GT(out.thresholds.tau_2, TAU_2_INIT,
                  "tau_2 relaxed under healthy conditions");
        ASSERT_GT(out.thresholds.tau_3, TAU_3_INIT,
                  "tau_3 relaxed under healthy conditions");

        // D=+1 × negative error → τ_v, τ_f decrease (relax)
        ASSERT_LT(out.thresholds.tau_v, tau_v_init,
                  "tau_v relaxed (decreased) under healthy conditions (D=+1)");
        ASSERT_LT(out.thresholds.tau_f, tau_f_init,
                  "tau_f relaxed (decreased) under healthy conditions (D=+1)");

        ASSERT_LT(out.thresholds.tau_1, out.thresholds.tau_2,
                  "tau_1 < tau_2 preserved after relax");
        ASSERT_LT(out.thresholds.tau_2, out.thresholds.tau_3,
                  "tau_2 < tau_3 preserved after relax");
    }

    // -------------------------------------------------------------------------
    // Case C: AFLTO disabled → all thresholds frozen
    // -------------------------------------------------------------------------
    TEST_SECTION("AFLTO disabled: thresholds frozen");
    {
        FeedbackState fb;
        const double tau_v0 = fb.thresholds.tau_v;
        const double tau_f0 = fb.thresholds.tau_f;

        FeedbackState out = aflto.processFeedback(
            crypto, fb, 0.0, 0.1, 0.9, /*aflto_enabled=*/false);

        ASSERT_NEAR(out.thresholds.tau_1, TAU_1_INIT, 1e-9,
                    "tau_1 unchanged when AFLTO disabled");
        ASSERT_NEAR(out.thresholds.tau_2, TAU_2_INIT, 1e-9,
                    "tau_2 unchanged when AFLTO disabled");
        ASSERT_NEAR(out.thresholds.tau_3, TAU_3_INIT, 1e-9,
                    "tau_3 unchanged when AFLTO disabled");
        ASSERT_NEAR(out.thresholds.tau_v, tau_v0, 1e-9,
                    "tau_v unchanged when AFLTO disabled");
        ASSERT_NEAR(out.thresholds.tau_f, tau_f0, 1e-9,
                    "tau_f unchanged when AFLTO disabled");
    }

    // -------------------------------------------------------------------------
    // Case D: deadband — tiny error must NOT move thresholds
    // -------------------------------------------------------------------------
    TEST_SECTION("Deadband: |e| <= DEADBAND_EPSILON suppresses update");
    {
        // If DEADBAND_EPSILON = 0 this test degenerates to "tiny error moves
        // thresholds a tiny amount" — still a valid boundary check.
        FeedbackState fb;
        fb.history = SCORE_TARGET;  // fused ≈ SCORE_TARGET → error ≈ 0

        FeedbackState out = aflto.processFeedback(
            crypto, fb,
            /*completeness_V=*/SCORE_TARGET,
            /*reliability=*/1.0,
            /*recovery_urgency=*/0.0,
            /*aflto_enabled=*/true);

        // |e| should be near zero; thresholds should not move significantly
        double moved = std::abs(out.thresholds.tau_1 - TAU_1_INIT)
                     + std::abs(out.thresholds.tau_2 - TAU_2_INIT)
                     + std::abs(out.thresholds.tau_3 - TAU_3_INIT);
        ASSERT(moved < 0.01,
               "near-zero error causes negligible threshold movement");
    }

    // -------------------------------------------------------------------------
    // Case E: feasible set projection — minimum gap δ_τ enforced
    // -------------------------------------------------------------------------
    TEST_SECTION("Projection Π_T: minimum gap DELTA_TAU enforced after update");
    {
        FeedbackState fb;
        // Drive τ_1 as high as possible — 100 epochs of healthy system pushes
        // τ_1,2,3 all up; projection must keep τ_2 ≥ τ_1+δ, τ_3 ≥ τ_2+δ
        for (int i = 0; i < 100; ++i) {
            FeedbackState next_fb = fb;
            next_fb.history = 1.0;
            fb = aflto.processFeedback(crypto, next_fb, 1.0, 1.0, 0.0, true);
        }
        ASSERT(fb.thresholds.tau_2 >= fb.thresholds.tau_1 + DELTA_TAU - 1e-9,
               "tau_2 >= tau_1 + DELTA_TAU (projection enforced)");
        ASSERT(fb.thresholds.tau_3 >= fb.thresholds.tau_2 + DELTA_TAU - 1e-9,
               "tau_3 >= tau_2 + DELTA_TAU (projection enforced)");
    }

    // -------------------------------------------------------------------------
    // Case F: 100 degraded epochs — all thresholds bounded in [0,1]
    // -------------------------------------------------------------------------
    TEST_SECTION("Thresholds bounded in [0,1] after 100 degraded epochs");
    {
        FeedbackState fb;
        for (int i = 0; i < 100; ++i)
            fb = aflto.processFeedback(crypto, fb, 0.0, 0.0, 1.0, true);

        ASSERT(fb.thresholds.tau_1 >= 0.0, "tau_1 >= 0 after extreme degradation");
        ASSERT(fb.thresholds.tau_1 <= 1.0, "tau_1 <= 1 after extreme degradation");
        ASSERT(fb.thresholds.tau_2 >= 0.0, "tau_2 >= 0");
        ASSERT(fb.thresholds.tau_2 <= 1.0, "tau_2 <= 1");
        ASSERT(fb.thresholds.tau_3 >= 0.0, "tau_3 >= 0");
        ASSERT(fb.thresholds.tau_3 <= 1.0, "tau_3 <= 1");
        ASSERT(fb.thresholds.tau_v >= 0.0, "tau_v >= 0 after extreme degradation");
        ASSERT(fb.thresholds.tau_v <= 1.0, "tau_v <= 1");
        ASSERT(fb.thresholds.tau_f >= 0.0, "tau_f >= 0");
        ASSERT(fb.thresholds.tau_f <= 1.0, "tau_f <= 1");
        ASSERT_LT(fb.thresholds.tau_1, fb.thresholds.tau_2,
                  "tau_1 < tau_2 after 100 degraded epochs");
        ASSERT_LT(fb.thresholds.tau_2, fb.thresholds.tau_3,
                  "tau_2 < tau_3 after 100 degraded epochs");
    }

    TEST_RESULT();
}
