#include "aflto.hpp"
#include "config.hpp"
#include <algorithm>
#include <cmath>

namespace plosha {

// Phase V Step 1: Determine final aggregate
PaillierCiphertext AFLTOEngine::determineFinalAggregate(
    const PaillierCiphertext& C_agg,
    const PaillierCiphertext& C_agg_recovered,
    bool completeness_flag, bool recovery_success) {
    // If complete, use original aggregate
    if (completeness_flag) return C_agg;
    // If recovery succeeded, use recovered
    if (recovery_success) return C_agg_recovered;
    // Otherwise, use best-effort original
    return C_agg;
}

// Phase V Step 1b: Sign and commit (real ECDSA signature, timed)
void AFLTOEngine::signAndCommit(CryptoWrapper& crypto,
                                 const std::string& transaction_data) {
    crypto.ecdsaSign(transaction_data);
}

// Phase V Step 2: Performance score (paper Eq. 41)
// Score_i(t) = ω₁·V + ω₂·Rel
double AFLTOEngine::evaluatePerformance(double completeness_V, double reliability) {
    return OMEGA_SCORE_1 * completeness_V + OMEGA_SCORE_2 * reliability;
}

// Phase V Step 3: Update history and compute error (paper Eqs. 43-46)
// Hist_i(t+1) = γ·Hist_i(t) + (1−γ)·Score_i(t)
// Score_i*(t) = α_h·Hist_i(t+1) + (1−α_h)·Score_i(t)
// e_i(t) = κ₁·(S̄ − Score*) + κ₂·RU + κ₃·(1 − Rel)   (R3: uses SCORE_TARGET)
void AFLTOEngine::updateHistoryAndError(FeedbackState& fb, double score,
                                         double recovery_urgency, double reliability) {
    fb.score = score;
    fb.history = GAMMA_HIST * fb.history + (1.0 - GAMMA_HIST) * score;
    fb.fused_score = ALPHA_H * fb.history + (1.0 - ALPHA_H) * score;
    fb.error = KAPPA_1 * (SCORE_TARGET - fb.fused_score)
             + KAPPA_2 * recovery_urgency
             + KAPPA_3 * (1.0 - reliability);
}

// Phase V Step 4: Direction-aware threshold update (paper Eq. aflto-update)
// τ(t+1) = Π_T(τ(t) + D·μ·ẽ(t))
// D = diag(+1, -1, -1, -1, -1, +1) for [τ_v, τ_r, τ_1, τ_2, τ_3, τ_f]
//   τ_v, τ_f (lower-activation): D=+1 → increase under positive error (more sensitive)
//   τ_r, τ_1, τ_2, τ_3 (upper-activation): D=-1 → decrease under positive error
// Deadband: suppress updates when |e| ≤ DEADBAND_EPSILON
// Projection Π_T enforces [0,1] bounds and τ_1+δ ≤ τ_2, τ_2+δ ≤ τ_3
void AFLTOEngine::updateThresholds(FeedbackState& fb) {
    auto& t = fb.thresholds;

    // Deadband: suppress minor fluctuations (paper Eq. deadband)
    double e = (std::abs(fb.error) <= DEADBAND_EPSILON) ? 0.0 : fb.error;
    if (e == 0.0) return;

    double delta = MU_LEARNING * e;

    auto project = [](double val) { return std::max(0.0, std::min(1.0, val)); };

    // D=-1 (upper-activation: decrease with positive error)
    t.tau_1 = project(t.tau_1 - delta);
    t.tau_2 = project(t.tau_2 - delta);
    t.tau_3 = project(t.tau_3 - delta);
    t.tau_r = project(t.tau_r - delta * 0.5);

    // D=+1 (lower-activation: increase with positive error)
    t.tau_v = project(t.tau_v + delta * 0.5);
    t.tau_f = project(t.tau_f + delta * 0.5);

    // Projection Π_T: enforce τ_1 + δ_τ ≤ τ_2 ≤ τ_3 - δ_τ (paper feasible set T)
    if (t.tau_2 < t.tau_1 + DELTA_TAU) t.tau_2 = t.tau_1 + DELTA_TAU;
    if (t.tau_3 < t.tau_2 + DELTA_TAU) t.tau_3 = t.tau_2 + DELTA_TAU;
    t.tau_2 = project(t.tau_2);
    t.tau_3 = project(t.tau_3);
}

// Full AFLTO pipeline
FeedbackState AFLTOEngine::processFeedback(CryptoWrapper& /*crypto*/,
                                            const FeedbackState& previous,
                                            double completeness_V, double reliability,
                                            double recovery_urgency,
                                            bool aflto_enabled) {
    FeedbackState fb = previous;

    double score = evaluatePerformance(completeness_V, reliability);
    updateHistoryAndError(fb, score, recovery_urgency, reliability);

    if (aflto_enabled) {
        updateThresholds(fb);
    }
    // If AFLTO disabled, thresholds remain at initial values (static)

    return fb;
}

} // namespace plosha
