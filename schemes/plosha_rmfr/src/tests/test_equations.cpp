// T2: every equation in phases.cpp against hand-computed values from
// References/PLOSHA-RMFR.tex (Phase II-V). Each expected value below is
// computed by hand from the paper's formula, not by calling the code.

#include "../config.hpp"
#include "../phases.hpp"
#include "assert.hpp"

#include <array>
#include <cmath>
#include <random>

using namespace plosha;

int main() {
    const double E = 1e-12;
    PhaseIIWeights w{0.3, 0.5, 0.3, 0.2, 0.6, 0.4};

    TEST_SECTION("Phase II: EWMA, Cap, FE, Risk, Status (tex 916-1038)");
    {
        NodeState cur{0.6, 0.2, 0.4, 0.9}, prev{0.2, 0.4, 0.0, 1.0};
        NodeState h = ewma(cur, prev, 0.3);
        ASSERT_NEAR(h.W, 0.3 * 0.6 + 0.7 * 0.2, E, "EWMA W");
        ASSERT_NEAR(h.Q, 0.3 * 0.2 + 0.7 * 0.4, E, "EWMA Q");
        ASSERT_NEAR(h.L, 0.3 * 0.4, E, "EWMA L");
        ASSERT_NEAR(h.Rel, 0.3 * 0.9 + 0.7 * 1.0, E, "EWMA Rel");
        NodeState s{0.5, 0.4, 0.2, 0.8};
        // Cap = Rel (1 - (0.5*0.5 + 0.3*0.4 + 0.2*0.2)) = 0.8 * 0.59 = 0.472
        ASSERT_NEAR(capacityScore(s, w), 0.472, E, "Cap");
        // FE = W Q (1 - Rel) = 0.5*0.4*0.2 = 0.04
        ASSERT_NEAR(failureExposure(s), 0.04, E, "FE");
        // Risk = 0.6 (1 - 0.472) + 0.4 * 0.04 = 0.3168 + 0.016 = 0.3328
        ASSERT_NEAR(riskScore(0.472, 0.04, w), 0.3328, E, "Risk");
        Prediction p = predict(s, true, true, w);
        ASSERT_NEAR(p.risk, 0.3328, E, "predict() uses Cap/FE/Risk");
        Prediction un = predict(s, false, true, w);
        ASSERT(un.cap == 0.0 && un.fe == 1.0 && un.risk == 1.0 && !un.available, "unavailable -> Cap 0, FE 1, Risk 1");
        Prediction st = predict(s, true, false, w);
        ASSERT(st.cap == 0.0 && st.risk == 1.0 && st.available, "stale telemetry -> Cap 0, Risk 1");
        ASSERT(classify(un, 0.5) == NodeStatus::Unavailable, "Status Unavailable");
        ASSERT(classify(p, 0.3328) == NodeStatus::Critical, "Status Critical at Risk == tau_r");
        ASSERT(classify(p, 0.34) == NodeStatus::Stable, "Status Stable below tau_r");
        Prediction nr = predictNoRisk(s, true, true, w);
        ASSERT_NEAR(nr.cap, 0.59, E, "NoRisk Cap ignores Rel");
        ASSERT_NEAR(nr.risk, 0.41, E, "NoRisk Risk = 1 - Cap");
    }

    TEST_SECTION("Phase III: a, b, J, closed-form m* (tex 1099-1163)");
    {
        PartitionCosts c{2.0, 1.0, 0.5, 3.0, 0.1};
        ASSERT_NEAR(slotOverhead(0.5, c), 2.0 / 0.5 + 1.5, E, "a with Cap 0.5");
        ASSERT_NEAR(slotOverhead(0.0, c), 2.0 / 0.1 + 1.5, E, "a uses c0 floor");
        ASSERT_NEAR(slotOverheadRiskOnly(c), 3.5, E, "Risk-Only a");
        ASSERT_NEAR(reconstructionCoefficient(0.25, 200, c), 0.25 * 3.0 * 200, E, "b = Risk beta_rec N");
        ASSERT_NEAR(partitionObjective(4, 2.0, 32.0), 8.0 + 8.0, E, "J(m) = a m + b/m");
        ASSERT_EQ(optimalSlots(2.0, 0.0, 16), 1, "b = 0 -> m* = 1");
        ASSERT_EQ(optimalSlots(2.0, 32.0, 16), 4, "sqrt(b/a) = 4 exactly");
        // sqrt(12/1) = 3.46: J(3) = 3 + 4 = 7, J(4) = 4 + 3 = 7 -> tie -> 3
        ASSERT_EQ(optimalSlots(1.0, 12.0, 16), 3, "tie resolved toward smaller m");
        // sqrt(20) = 4.47: J(4) = 9, J(5) = 9 -> tie -> 4
        ASSERT_EQ(optimalSlots(1.0, 20.0, 16), 4, "second tie case");
        // sqrt(30) = 5.48: J(5) = 11, J(6) = 11 -> 5
        ASSERT_EQ(optimalSlots(1.0, 30.0, 16), 5, "third tie case");
        // sqrt(13) = 3.61: J(3) = 7.333, J(4) = 7.25 -> 4
        ASSERT_EQ(optimalSlots(1.0, 13.0, 16), 4, "ceil wins when strictly lower");
        ASSERT_EQ(optimalSlots(1.0, 10000.0, 16), 16, "clipped to m_max");
        ASSERT_EQ(optimalSlots(100.0, 1.0, 16), 1, "clipped to 1");
        // Brute force over [1, m_max]: m* is a minimizer and the smallest one.
        std::mt19937_64 rng(7);
        std::uniform_real_distribution<double> ua(0.01, 50), ub(0, 5000);
        int bad = 0;
        for (int t = 0; t < 20000; ++t) {
            const double a = ua(rng), b = ub(rng);
            const int ms = optimalSlots(a, b, 16);
            int best = 1;
            for (int m = 2; m <= 16; ++m)
                if (partitionObjective(m, a, b) < partitionObjective(best, a, b) - 1e-12) best = m;
            if (ms != best && std::fabs(partitionObjective(ms, a, b) - partitionObjective(best, a, b)) > 1e-9) bad++;
        }
        ASSERT_EQ(bad, 0, "closed form equals brute-force argmin on 20000 random (a, b)");
        ASSERT_NEAR(operationalCompleteness(0, 0), 1.0, E, "V_op = 1 when nothing is due");
        ASSERT_NEAR(operationalCompleteness(3, 4), 0.75, E, "V_op = |R cap E_cp| / |E_cp|");
    }

    TEST_SECTION("Phase IV: Phi, RU, B, Mode, guards, candidates, Rel (tex 1524-2024)");
    {
        RmfrWeights r{0.5, 0.25, 0.25, 0.5, 0.3, 0.2, 0.7, 0.6, 0.4};
        Thresholds t{0.8, 0.45, 0.2, 0.3, 0.6, 0.2};
        ASSERT(recoveryRequest(false, 1.0, 0.8), "Phi = 1 when owner unavailable");
        ASSERT(recoveryRequest(true, 0.79, 0.8), "Phi = 1 when V_op < tau_v");
        ASSERT(!recoveryRequest(true, 0.8, 0.8), "Phi = 0 at V_op == tau_v");
        // RU = 0.5*0.4 + 0.25*(1-0.9) + 0.25*(1-0.8) = 0.2 + 0.025 + 0.05 = 0.275
        ASSERT_NEAR(recoveryUrgency(0.4, 0.9, 0.8, true, r), 0.275, E, "RU");
        ASSERT_NEAR(recoveryUrgency(0.0, 1.0, 1.0, false, r), 1.0, E, "RU = 1 for unavailable owner");
        ASSERT(failoverCondition(false, 0.0, 1.0, t), "B when unavailable");
        ASSERT(failoverCondition(true, 0.6, 1.0, t), "B when RU >= tau_3");
        ASSERT(failoverCondition(true, 0.0, 0.2, t), "B when Rel <= tau_f");
        ASSERT(!failoverCondition(true, 0.59, 0.21, t), "no B otherwise");
        ASSERT(recoveryMode(true, true, 0.9, t) == RecoveryMode::Failover, "B -> Failover first");
        ASSERT(recoveryMode(false, true, 0.9, t) == RecoveryMode::MicroRecovery, "Phi -> MicroRecovery");
        ASSERT(recoveryMode(false, false, 0.2, t) == RecoveryMode::Delegation, "RU >= tau_1 -> Delegation");
        ASSERT(recoveryMode(false, false, 0.19, t) == RecoveryMode::Normal, "else Normal");
        ASSERT(delegationKind(0.25, t) == DelegationKind::Standby, "tau_1 <= RU < tau_2 -> Standby");
        ASSERT(delegationKind(0.3, t) == DelegationKind::Active, "tau_2 <= RU < tau_3 -> Active");
        ASSERT(delegationKind(0.6, t) == DelegationKind::None, "RU >= tau_3 is not delegation");
        RecoveryControl rc;
        ASSERT(allowNonEmergency(rc, 10, 5, 3, 60), "first activation allowed");
        rc.t_last = 8;
        ASSERT(!allowNonEmergency(rc, 10, 5, 3, 60), "cooldown blocks");
        ASSERT(allowNonEmergency(rc, 13, 5, 3, 60), "after cooldown allowed");
        rc.b = 3;
        ASSERT(!allowNonEmergency(rc, 20, 5, 3, 60), "budget B_max blocks");
        rc.b = 0;
        rc.active = true;
        ASSERT(!allowNonEmergency(rc, 20, 5, 3, 60), "active recovery blocks");
        ASSERT(!allowNonEmergency(RecoveryControl{}, 60, 5, 3, 60), "deadline blocks");
        RecoveryControl rf;
        rf.active = true;
        rf.t_last = 59;
        ASSERT(allowEmergency(rf, 59.5, 2, 60), "emergency bypasses cooldown and active flag");
        rf.f = 2;
        ASSERT(!allowEmergency(rf, 59.5, 2, 60), "B_fail blocks");
        // min(3, 1 + floor(60/5)) + 2 = 5
        ASSERT_EQ(activationBound(3, 60, 5, 2), 5, "activation bound");
        ASSERT_EQ(activationBound(30, 60, 20, 1), 5, "bound limited by cooldown");
        Prediction p{0.5, 0.1, 0.3, true};
        ASSERT(candidateEligible(true, true, true, p, 0.9, 0.2, t), "eligible candidate");
        ASSERT(!candidateEligible(true, false, true, p, 0.9, 0.2, t), "not attested");
        ASSERT(!candidateEligible(true, true, false, p, 0.9, 0.2, t), "stale");
        ASSERT(!candidateEligible(true, true, true, Prediction{0.1, 0, 0.3, true}, 0.9, 0.2, t), "Cap < c_min");
        ASSERT(!candidateEligible(true, true, true, p, 0.2, 0.2, t), "Rel <= tau_f");
        ASSERT(!candidateEligible(true, true, true, Prediction{0.5, 0, 0.45, true}, 0.9, 0.2, t), "Risk >= tau_r");
        // U = 0.5*0.5 + 0.3*0.9 + 0.2*(1-0.3) = 0.25 + 0.27 + 0.14 = 0.66
        ASSERT_NEAR(candidateUtility(p, 0.9, r), 0.66, E, "candidate utility");
        // Y = 0.6*1 + 0.4*1 = 1; Rel' = 0.7*0.5 + 0.3*1 = 0.65
        ASSERT_NEAR(reliabilityUpdate(0.5, false, 1.0, r), 0.65, E, "Rel update, full execution");
        // Y = 0.6*0 + 0.4*0.5 = 0.2; Rel' = 0.7*0.5 + 0.3*0.2 = 0.41
        ASSERT_NEAR(reliabilityUpdate(0.5, false, 0.5, r), 0.41, E, "Rel update, partial");
        ASSERT_NEAR(reliabilityUpdate(0.5, true, 1.0, r), 0.35, E, "outage -> Y = 0");
    }

    TEST_SECTION("Phase V: AFLTO (tex 2122-2221)");
    {
        AfltoParams p = afltoParams();
        AfltoState s;
        s.tau = initialThresholds();
        ASSERT_EQ(s.hist, 1.0, "Hist(0) = 1");
        const double v = 0.9, rel = 0.8, ru = 0.5;
        AfltoStep st = afltoUpdate(s, v, rel, ru, p);
        const double score = p.omega1 * v + p.omega2 * rel;
        const double hist = p.gamma * 1.0 + (1 - p.gamma) * score;
        const double fused = p.alpha_h * hist + (1 - p.alpha_h) * score;
        const double err = p.kappa1 * (p.s_target - fused) + p.kappa2 * (ru - p.ru_target) +
                           p.kappa3 * (p.rel_target - rel);
        ASSERT_NEAR(st.score, score, E, "Score");
        ASSERT_NEAR(st.hist_next, hist, E, "Hist(t+1)");
        ASSERT_NEAR(st.fused, fused, E, "Score*");
        ASSERT_NEAR(st.error, err, E, "error e(t)");
        ASSERT(err > p.epsilon, "this case has a positive error outside the deadband");
        const std::array<double, 6> D = {1, -1, -1, -1, -1, 1};
        auto t0 = s.tau.vec(), t1 = st.tau_next.vec();
        for (int i = 0; i < 6; ++i)
            ASSERT_NEAR(t1[i], t0[i] + D[i] * p.mu[i] * err, 1e-12, "tau[" << i << "] moves by D mu e (interior)");
        AfltoStep dz = afltoUpdate(s, 0.0, 0.0, 0.0, p);
        (void)dz;
        // Deadband: construct |e| <= epsilon.
        AfltoParams q = p;
        q.epsilon = 10.0;
        AfltoStep db = afltoUpdate(s, v, rel, ru, q);
        ASSERT_EQ(db.error_db, 0.0, "deadband zeroes small errors");
        for (int i = 0; i < 6; ++i) ASSERT_NEAR(db.tau_next.vec()[i], t0[i], E, "no movement inside deadband");
        // Projection of the ordered triple: z = (0.5, 0.3, 0.6), delta 0.05, wide box.
        AfltoParams w = p;
        w.lower = {0.01, 0, 0, 0, 0, 0};
        w.upper = {1, 1, 1, 1, 1, 1};
        auto pr = projectThresholds({0.9, 0.5, 0.5, 0.3, 0.6, 0.2}, w);
        // Shifted y = (0.5, 0.25, 0.5): pool first two -> 0.375 -> x = (0.375, 0.425, 0.6)
        ASSERT_NEAR(pr[2], 0.375, 1e-9, "projection tau_1");
        ASSERT_NEAR(pr[3], 0.425, 1e-9, "projection tau_2");
        ASSERT_NEAR(pr[4], 0.6, 1e-9, "projection tau_3");
        // Projection optimality: no feasible point sampled is closer than Pi(z).
        std::mt19937_64 rng(11);
        std::uniform_real_distribution<double> u(-0.5, 1.5), uf(0, 1);
        int infeasible = 0, beaten = 0;
        for (int t = 0; t < 3000; ++t) {
            std::array<double, 6> z;
            for (auto& x : z) x = u(rng);
            auto x = projectThresholds(z, p);
            if (!thresholdsFeasible(x, p)) infeasible++;
            double dx = 0;
            for (int i = 0; i < 6; ++i) dx += (x[i] - z[i]) * (x[i] - z[i]);
            for (int k = 0; k < 200; ++k) {
                std::array<double, 6> y;
                for (int i = 0; i < 6; ++i) y[i] = p.lower[i] + uf(rng) * (p.upper[i] - p.lower[i]);
                // Also sample near the projection to probe local optimality.
                if (k % 2) for (int i = 0; i < 6; ++i) y[i] = x[i] + (uf(rng) - 0.5) * 0.02;
                if (!thresholdsFeasible(y, p, 0.0)) continue;
                double dy = 0;
                for (int i = 0; i < 6; ++i) dy += (y[i] - z[i]) * (y[i] - z[i]);
                if (dy < dx - 1e-9) beaten++;
            }
        }
        ASSERT_EQ(infeasible, 0, "projection always lands in T");
        ASSERT_EQ(beaten, 0, "no sampled feasible point is closer than the projection");
        ASSERT(thresholdsFeasible(initialThresholds().vec(), p), "initial thresholds are in T");
    }

    TEST_SECTION("Configured weights satisfy the paper's constraints");
    {
        auto a = phase2Weights();
        ASSERT_NEAR(a.omega_w + a.omega_q + a.omega_l, 1.0, E, "omega sum to 1");
        ASSERT_NEAR(a.eta1 + a.eta2, 1.0, E, "eta sum to 1");
        ASSERT(a.alpha > 0 && a.alpha < 1, "alpha in (0,1)");
        auto r = rmfrWeights();
        ASSERT_NEAR(r.rho1 + r.rho2 + r.rho3, 1.0, E, "rho sum to 1");
        ASSERT_NEAR(r.alpha_c + r.alpha_r + r.alpha_k, 1.0, E, "alpha_c,r,k sum to 1");
        ASSERT_NEAR(r.lambda_s + r.lambda_v, 1.0, E, "lambda sum to 1");
        ASSERT(r.beta_r >= 0 && r.beta_r < 1, "beta_r in [0,1)");
        auto p = afltoParams();
        ASSERT_NEAR(p.omega1 + p.omega2, 1.0, E, "AFLTO omega sum to 1");
        ASSERT_NEAR(p.kappa1 + p.kappa2 + p.kappa3, 1.0, E, "kappa sum to 1");
        ASSERT(p.lower[0] > 0 && p.delta_tau > 0, "lower tau_v > 0, delta > 0");
    }
    TEST_SECTION("Status reports, assessment scope, key use, commit (tex 622-623, 831-866, 1029-1046, 4431-4433)");
    {
        StatusReport sr;
        sr.i = 3; sr.e = 7; sr.q = 0x0102030405060708ULL; sr.t = 1.5; sr.W = 0.25; sr.Q = 0.5;
        const auto m = statusMessage(sr);
        ASSERT(m.size() == 4 + 4 + 4 + 8 + 8 + 8 + 8 && m[0] == 'S' && m[1] == 'T' && m[2] == 'A' && m[3] == 'T',
               "[SR] message is STAT, i, e, q, t, W, Q in order (no L: the KRM measures it)");
        ASSERT(m[7] == 3 && m[11] == 7 && m[12] == 0x01 && m[19] == 0x08, "[SR] fields are big-endian in order i, e, q");
        StatusReport sr2 = sr; sr2.W = 0.26;
        ASSERT(statusMessage(sr2) != m, "[SR] W is covered by the signed message");
        const double now = 3.0, fw = 10.0;
        ASSERT(validStatus(sr, 7, 5, now, fw) == StatusCheck::Ok, "[SR] current epoch, new q, fresh, in range: accepted");
        ASSERT(validStatus(sr, 6, 5, now, fw) == StatusCheck::WrongEpoch, "[SR] e != e_cur rejected");
        StatusReport rp = sr; rp.q = 5;
        ASSERT(validStatus(rp, 7, 5, now, fw) == StatusCheck::Replayed, "[SR] q = q_last rejected as replay");
        rp.q = 4;
        ASSERT(validStatus(rp, 7, 5, now, fw) == StatusCheck::Replayed, "[SR] q < q_last rejected as replay");
        ASSERT(validStatus(sr, 7, 5, sr.t + fw + 0.1, fw) == StatusCheck::Stale, "[SR] older than the freshness window rejected");
        ASSERT(validStatus(sr, 7, 5, sr.t - 0.1, fw) == StatusCheck::Stale, "[SR] timestamp in the future rejected");
        StatusReport rg = sr; rg.Q = 1.01;
        ASSERT(validStatus(rg, 7, 5, now, fw) == StatusCheck::OutOfRange, "[SR] Q > 1 rejected (RangeValid)");
        rg = sr; rg.W = -0.01;
        ASSERT(validStatus(rg, 7, 5, now, fw) == StatusCheck::OutOfRange, "[SR] W < 0 rejected (RangeValid)");

        ASSERT(!needsAssessment(NodeStatus::Stable), "[ASSESS] stable nodes are not assessed");
        ASSERT(needsAssessment(NodeStatus::Critical) && needsAssessment(NodeStatus::Unavailable),
               "[ASSESS] critical and unavailable nodes are assessed");

        ASSERT(keyUsePolicy(0, AEAD_KEY_USE_LIMIT) == KeyUse::Ok, "[KEYUSE] fresh key usable");
        ASSERT(keyUsePolicy(AEAD_KEY_USE_LIMIT / 2 - 1, AEAD_KEY_USE_LIMIT) == KeyUse::Ok, "[KEYUSE] below half the limit usable");
        ASSERT(keyUsePolicy(AEAD_KEY_USE_LIMIT / 2, AEAD_KEY_USE_LIMIT) == KeyUse::Rotate, "[KEYUSE] rotated at half the limit");
        ASSERT(keyUsePolicy(AEAD_KEY_USE_LIMIT, AEAD_KEY_USE_LIMIT) == KeyUse::Refuse, "[KEYUSE] refused at the limit");
        ASSERT(AEAD_KEY_USE_LIMIT <= (1ULL << 32), "[KEYUSE] limit within the AES-GCM 2^32 random-nonce bound");

        ASSERT(committedBy(29.0, 30.0) && committedBy(30.0, 30.0), "[COMMIT] frozen at or before the deadline commits");
        ASSERT(!committedBy(30.5, 30.0), "[COMMIT] frozen 0.5 s after the deadline does not commit");
        ASSERT(!committedBy(-1.0, 30.0), "[COMMIT] never frozen does not commit");
    }

    TEST_RESULT();
}
