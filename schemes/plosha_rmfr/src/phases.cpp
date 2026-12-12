#include "phases.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace plosha {

// ---------------------------------------------------------------------------
// Phase II
// ---------------------------------------------------------------------------
NodeState ewma(const NodeState& c, const NodeState& h, double a) {
    if (!(a > 0.0 && a < 1.0)) throw std::invalid_argument("alpha must be in (0,1)");
    return {a * c.W + (1 - a) * h.W, a * c.Q + (1 - a) * h.Q, a * c.L + (1 - a) * h.L,
            a * c.Rel + (1 - a) * h.Rel};
}

double capacityScore(const NodeState& h, const PhaseIIWeights& w) {
    return h.Rel * (1.0 - (w.omega_w * h.W + w.omega_q * h.Q + w.omega_l * h.L));
}

double failureExposure(const NodeState& h) { return h.W * h.Q * (1.0 - h.Rel); }

double riskScore(double cap, double fe, const PhaseIIWeights& w) {
    return w.eta1 * (1.0 - cap) + w.eta2 * fe;
}

Prediction predict(const NodeState& h, bool available, bool fresh, const PhaseIIWeights& w) {
    Prediction p;
    p.available = available;
    if (!available || !fresh) return p;  // Cap=0, FE=1, Risk=1
    p.cap = capacityScore(h, w);
    p.fe = failureExposure(h);
    p.risk = riskScore(p.cap, p.fe, w);
    return p;
}

Prediction predictNoRisk(const NodeState& h, bool available, bool fresh,
                         const PhaseIIWeights& w) {
    Prediction p;
    p.available = available;
    if (!available || !fresh) return p;
    p.cap = 1.0 - (w.omega_w * h.W + w.omega_q * h.Q + w.omega_l * h.L);
    p.fe = 0.0;
    p.risk = 1.0 - p.cap;
    return p;
}

NodeStatus classify(const Prediction& p, double tau_r) {
    if (!p.available) return NodeStatus::Unavailable;
    return (p.risk >= tau_r) ? NodeStatus::Critical : NodeStatus::Stable;
}

bool needsAssessment(NodeStatus s) { return s != NodeStatus::Stable; }

bool committedBy(double t_freeze, double deadline) {
    return t_freeze >= 0.0 && t_freeze <= deadline + 1e-9;
}

std::vector<uint8_t> statusMessage(const StatusReport& sr) {
    std::vector<uint8_t> m = {'S', 'T', 'A', 'T'};
    auto put = [&m](uint64_t v, int bytes) {
        for (int b = bytes - 1; b >= 0; --b) m.push_back(static_cast<uint8_t>(v >> (8 * b)));
    };
    put(sr.i, 4);
    put(sr.e, 4);
    put(sr.q, 8);
    put(static_cast<uint64_t>(std::llround(sr.t * 1e6)), 8);
    for (double x : {sr.W, sr.Q}) put(static_cast<uint64_t>(std::llround(x * 1e9)), 8);
    return m;
}

KeyUse keyUsePolicy(uint64_t uses, uint64_t limit) {
    if (uses >= limit) return KeyUse::Refuse;
    if (uses >= limit / 2) return KeyUse::Rotate;
    return KeyUse::Ok;
}

StatusCheck validStatus(const StatusReport& sr, uint32_t e_cur, uint64_t q_last, double now,
                        double fresh_window) {
    if (sr.e != e_cur) return StatusCheck::WrongEpoch;
    if (sr.q <= q_last) return StatusCheck::Replayed;
    if (!(sr.t <= now && now - sr.t <= fresh_window)) return StatusCheck::Stale;
    for (double x : {sr.W, sr.Q})
        if (!(x >= 0.0 && x <= 1.0)) return StatusCheck::OutOfRange;
    return StatusCheck::Ok;
}

// ---------------------------------------------------------------------------
// Phase III
// ---------------------------------------------------------------------------
double slotOverhead(double cap, const PartitionCosts& c) {
    return c.beta_p / std::max(cap, c.c0) + c.beta_c + c.beta_s;
}

double slotOverheadRiskOnly(const PartitionCosts& c) {
    return c.beta_p + c.beta_c + c.beta_s;
}

double reconstructionCoefficient(double risk, double n_expected, const PartitionCosts& c) {
    return risk * c.beta_rec * n_expected;
}

double partitionObjective(int m, double a, double b) {
    if (m < 1) throw std::invalid_argument("m must be >= 1");
    return a * m + b / m;
}

int optimalSlots(double a, double b, int m_max) {
    if (!(a > 0.0)) throw std::invalid_argument("a_i(t) must be > 0");
    if (b < 0.0) throw std::invalid_argument("b_i(t) must be >= 0");
    if (m_max < 1) throw std::invalid_argument("m_max must be >= 1");
    if (b == 0.0) return 1;
    const double m_bar = std::min<double>(m_max, std::max(1.0, std::sqrt(b / a)));
    const int lo = static_cast<int>(std::floor(m_bar));
    const int hi = static_cast<int>(std::ceil(m_bar));
    // Ties resolved toward the smaller m.
    return (partitionObjective(hi, a, b) < partitionObjective(lo, a, b)) ? hi : lo;
}

double operationalCompleteness(int64_t covered_due, int64_t due) {
    if (due <= 0) return 1.0;
    return static_cast<double>(covered_due) / static_cast<double>(due);
}

// ---------------------------------------------------------------------------
// Phase IV
// ---------------------------------------------------------------------------
bool recoveryRequest(bool owner_available, double v_op, double tau_v) {
    return !owner_available || v_op < tau_v;
}

double recoveryUrgency(double risk, double v_op, double rel, bool owner_available,
                       const RmfrWeights& w) {
    if (!owner_available) return 1.0;
    return w.rho1 * risk + w.rho2 * (1.0 - v_op) + w.rho3 * (1.0 - rel);
}

bool failoverCondition(bool owner_available, double ru, double rel, const Thresholds& t) {
    return !owner_available || ru >= t.tau_3 || rel <= t.tau_f;
}

RecoveryMode recoveryMode(bool B, bool phi, double ru, const Thresholds& t) {
    if (B) return RecoveryMode::Failover;
    if (phi) return RecoveryMode::MicroRecovery;
    if (ru >= t.tau_1) return RecoveryMode::Delegation;
    return RecoveryMode::Normal;
}

DelegationKind delegationKind(double ru, const Thresholds& t) {
    if (ru >= t.tau_2 && ru < t.tau_3) return DelegationKind::Active;
    if (ru >= t.tau_1 && ru < t.tau_2) return DelegationKind::Standby;
    return DelegationKind::None;
}

bool allowNonEmergency(const RecoveryControl& rc, double t, double t_cool, int b_max,
                       double deadline) {
    return !rc.active && (t - rc.t_last >= t_cool) && rc.b < b_max && t < deadline;
}

bool allowEmergency(const RecoveryControl& rc, double t, int b_fail, double deadline) {
    return rc.f < b_fail && t < deadline;
}

int activationBound(int b_max, double epoch_len, double t_cool, int b_fail) {
    const int by_cool = 1 + static_cast<int>(std::floor(epoch_len / t_cool));
    return std::min(b_max, by_cool) + b_fail;
}

bool candidateEligible(bool available, bool attested, bool fresh, const Prediction& p,
                       double rel, double c_min, const Thresholds& t) {
    return available && attested && fresh && p.cap >= c_min && rel > t.tau_f &&
           p.risk < t.tau_r;
}

double candidateUtility(const Prediction& p, double rel, const RmfrWeights& w) {
    return w.alpha_c * p.cap + w.alpha_r * rel + w.alpha_k * (1.0 - p.risk);
}

double reliabilityUpdate(double rel, bool outage, double v_exec, const RmfrWeights& w) {
    const double y = outage ? 0.0
                            : w.lambda_s * (v_exec >= 1.0 ? 1.0 : 0.0) + w.lambda_v * v_exec;
    return w.beta_r * rel + (1.0 - w.beta_r) * y;
}

// ---------------------------------------------------------------------------
// Phase V
// ---------------------------------------------------------------------------
double performanceScore(double v_rec, double rel_next, const AfltoParams& p) {
    return p.omega1 * v_rec + p.omega2 * rel_next;
}

namespace {
// Exact Euclidean projection of (z1,z2,z3) onto
//   {l_i <= x_i <= u_i, x1 + d <= x2, x2 + d <= x3}.
// With y = (x1, x2 - d, x3 - 2d) the ordering becomes y1 <= y2 <= y3. The
// problem is a strictly convex QP with 8 inequality constraints; its unique
// minimizer solves the equality-constrained QP of its own active set. We
// enumerate every active set (each y_i free / at lower / at upper bound, each
// ordering constraint active or not), solve each equality QP in closed form
// (a block of equal variables takes the mean of its targets, or its common
// fixed bound), and return the feasible candidate with the smallest
// objective, which is the global minimizer.
std::array<double, 3> projectOrdered(const std::array<double, 3>& z,
                                     const std::array<double, 3>& l,
                                     const std::array<double, 3>& u, double d) {
    const std::array<double, 3> shift = {0.0, d, 2 * d};
    std::array<double, 3> w, lo, hi;
    for (int i = 0; i < 3; ++i) {
        w[i] = z[i] - shift[i];
        lo[i] = l[i] - shift[i];
        hi[i] = u[i] - shift[i];
        if (lo[i] > hi[i]) throw std::invalid_argument("empty threshold box");
    }
    const double tol = 1e-12;
    double best_f = std::numeric_limits<double>::infinity();
    std::array<double, 3> best{};
    for (int st = 0; st < 27; ++st) {
        const int state[3] = {st % 3, (st / 3) % 3, st / 9};  // 0 free, 1 lower, 2 upper
        for (int ord = 0; ord < 4; ++ord) {
            const bool join12 = ord & 1, join23 = ord & 2;
            // Blocks of consecutive equal variables.
            std::array<int, 3> blk = {0, join12 ? 0 : 1, 0};
            blk[2] = join23 ? blk[1] : blk[1] + 1;
            std::array<double, 3> y{};
            bool ok = true;
            for (int b = 0; b <= blk[2] && ok; ++b) {
                bool fixed = false;
                double fv = 0, sum = 0;
                int n = 0;
                for (int i = 0; i < 3; ++i) {
                    if (blk[i] != b) continue;
                    sum += w[i];
                    n++;
                    if (state[i] != 0) {
                        const double v = state[i] == 1 ? lo[i] : hi[i];
                        if (fixed && std::fabs(v - fv) > tol) ok = false;
                        fixed = true;
                        fv = v;
                    }
                }
                const double val = fixed ? fv : sum / n;
                for (int i = 0; i < 3; ++i)
                    if (blk[i] == b) y[i] = val;
            }
            if (!ok) continue;
            bool feasible = y[0] <= y[1] + tol && y[1] <= y[2] + tol;
            for (int i = 0; i < 3; ++i) feasible = feasible && y[i] >= lo[i] - tol && y[i] <= hi[i] + tol;
            if (!feasible) continue;
            double f = 0;
            for (int i = 0; i < 3; ++i) f += (y[i] - w[i]) * (y[i] - w[i]);
            if (f < best_f) {
                best_f = f;
                best = y;
            }
        }
    }
    if (!std::isfinite(best_f)) throw std::invalid_argument("threshold set T is empty");
    std::array<double, 3> x;
    for (int i = 0; i < 3; ++i) x[i] = std::min(u[i], std::max(l[i], best[i] + shift[i]));
    // Remove floating residue so feasibility holds exactly.
    if (x[1] < x[0] + d) x[1] = x[0] + d;
    if (x[2] < x[1] + d) x[2] = x[1] + d;
    return x;
}
} // namespace

std::array<double, 6> projectThresholds(const std::array<double, 6>& z, const AfltoParams& p) {
    std::array<double, 6> out{};
    // Separable coordinates: tau_v (0), tau_r (1), tau_f (5).
    for (int i : {0, 1, 5}) out[i] = std::min(p.upper[i], std::max(p.lower[i], z[i]));
    const auto o = projectOrdered({z[2], z[3], z[4]}, {p.lower[2], p.lower[3], p.lower[4]},
                                  {p.upper[2], p.upper[3], p.upper[4]}, p.delta_tau);
    out[2] = o[0];
    out[3] = o[1];
    out[4] = o[2];
    return out;
}

bool thresholdsFeasible(const std::array<double, 6>& t, const AfltoParams& p, double tol) {
    for (int i = 0; i < 6; ++i)
        if (t[i] < p.lower[i] - tol || t[i] > p.upper[i] + tol) return false;
    if (p.lower[0] <= 0.0) return false;
    return t[2] + p.delta_tau <= t[3] + tol && t[3] + p.delta_tau <= t[4] + tol;
}

AfltoStep afltoUpdate(const AfltoState& s, double v_rec, double rel_next, double ru,
                      const AfltoParams& p) {
    AfltoStep r;
    r.score = performanceScore(v_rec, rel_next, p);
    r.hist_next = p.gamma * s.hist + (1 - p.gamma) * r.score;
    r.fused = p.alpha_h * r.hist_next + (1 - p.alpha_h) * r.score;
    r.error = p.kappa1 * (p.s_target - r.fused) + p.kappa2 * (ru - p.ru_target) +
              p.kappa3 * (p.rel_target - rel_next);
    r.error_db = (std::fabs(r.error) <= p.epsilon) ? 0.0 : r.error;
    static const std::array<double, 6> D = {1, -1, -1, -1, -1, 1};
    auto z = s.tau.vec();
    for (int i = 0; i < 6; ++i) z[i] += D[i] * p.mu[i] * r.error_db;
    r.tau_next = Thresholds::from(projectThresholds(z, p));
    return r;
}

} // namespace plosha
