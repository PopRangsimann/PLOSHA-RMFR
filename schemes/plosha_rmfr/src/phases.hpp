#ifndef PLOSHA_PHASES_HPP
#define PLOSHA_PHASES_HPP

// Pure implementations of the paper's equations (References/PLOSHA-RMFR.tex).
// Every function names the tex lines it implements; tests/test_equations.cpp
// checks each one against hand-computed values.

#include <array>
#include <vector>
#include <cstdint>
#include <limits>

namespace plosha {

// ---------------------------------------------------------------------------
// Phase II (tex 828-1073)
// ---------------------------------------------------------------------------
struct NodeState {            // State_i(t) = [W, Q, L, Rel], all in [0,1]
    double W = 0.0, Q = 0.0, L = 0.0, Rel = 1.0;
};

struct Prediction {           // Pred_i(t) = [Cap, FE, Risk, A]
    double cap = 0.0, fe = 1.0, risk = 1.0;
    bool available = false;
};

enum class NodeStatus { Unavailable, Critical, Stable };

struct PhaseIIWeights {
    double alpha;             // EWMA alpha in (0,1)
    double omega_w, omega_q, omega_l;  // sum 1
    double eta1, eta2;        // sum 1
};

// tex 916-922: hat(t+1) = alpha*State(t) + (1-alpha)*hat(t)
NodeState ewma(const NodeState& current, const NodeState& prev_hat, double alpha);
// tex 953-962
double capacityScore(const NodeState& hat, const PhaseIIWeights& w);
// tex 982-987
double failureExposure(const NodeState& hat);
// tex 1000-1004
double riskScore(double cap, double fe, const PhaseIIWeights& w);
// tex 1013-1020: unavailable or stale -> Cap=0, FE=1, Risk=1.
Prediction predict(const NodeState& hat, bool available, bool fresh,
                   const PhaseIIWeights& w);
// Variant used by the NoRisk scheduler (Exp2): Risk ignores reliability,
// Risk = 1 - Cap with Cap computed without the Rel factor.
Prediction predictNoRisk(const NodeState& hat, bool available, bool fresh,
                         const PhaseIIWeights& w);
// tex 1029-1038
NodeStatus classify(const Prediction& p, double tau_r);
// Unavailable nodes go to failover and critical ones to recovery-mode
// assessment; stable nodes are not assessed (tex 1029-1046).
bool needsAssessment(NodeStatus s);
// Commit_j (tex 4431-4433): finalized (state frozen) no later than the
// deadline. Never frozen (t_freeze < 0) is not committed.
bool committedBy(double t_freeze, double deadline);

// Status report SR_i(t) = (i, e, q_i, t, W_i, Q_i) (tex 831-835), signed over
// STAT || SR (tex 840-845). L_i(t) is not part of SR: the KRM monitors it
// itself (tex 873-875).
struct StatusReport {
    uint32_t i = 0, e = 0;
    uint64_t q = 0;
    double t = 0.0;
    double W = 0.0, Q = 0.0;
};
std::vector<uint8_t> statusMessage(const StatusReport& sr);  // "STAT" || SR
// Valid_stat (tex 848-866) apart from Verify and Attest, which need keys:
// current epoch, increasing sequence number, freshness and range.
// Key rotation before counter exhaustion (tex 622-623): a key that has
// encrypted `uses` messages is rotated at half the AEAD per-key limit and
// refused at the limit.
enum class KeyUse { Ok, Rotate, Refuse };
KeyUse keyUsePolicy(uint64_t uses, uint64_t limit);
enum class StatusCheck { Ok, WrongEpoch, Replayed, Stale, OutOfRange };
StatusCheck validStatus(const StatusReport& sr, uint32_t e_cur, uint64_t q_last, double now,
                        double fresh_window);

// ---------------------------------------------------------------------------
// Phase III (tex 1085-1183, 1466-1533)
// ---------------------------------------------------------------------------
struct PartitionCosts {       // common normalized cost unit (ms)
    double beta_p;            // > 0, per-slot computation
    double beta_c;            // >= 0, per-slot communication
    double beta_s;            // >= 0, per-slot durable storage
    double beta_rec;          // > 0, per-report reconstruction
    double c0;                // (0,1], capacity floor
};

// tex 1099-1105
double slotOverhead(double cap, const PartitionCosts& c);
// Risk-Only variant (Exp4): overhead without the capacity-dependent term.
double slotOverheadRiskOnly(const PartitionCosts& c);
// tex 1116-1120
double reconstructionCoefficient(double risk, double n_expected, const PartitionCosts& c);
// tex 1127-1134
double partitionObjective(int m, double a, double b);
// tex 1144-1163: closed form, ties toward smaller m, b = 0 -> 1.
int optimalSlots(double a, double b, int m_max);

// tex 1509-1521: V_op = |R ∩ E_cp| / |E_cp|, 1 when nothing is due.
double operationalCompleteness(int64_t covered_due, int64_t due);

// ---------------------------------------------------------------------------
// Phase IV (tex 1593-2053)
// ---------------------------------------------------------------------------
struct RmfrWeights {
    double rho1, rho2, rho3;           // RU weights, sum 1
    double alpha_c, alpha_r, alpha_k;  // candidate utility, sum 1
    double beta_r;                     // reliability smoothing in [0,1)
    double lambda_s, lambda_v;         // sum 1
};

struct Thresholds {           // tau = [tau_v, tau_r, tau_1, tau_2, tau_3, tau_f]
    double tau_v, tau_r, tau_1, tau_2, tau_3, tau_f;
    std::array<double, 6> vec() const { return {tau_v, tau_r, tau_1, tau_2, tau_3, tau_f}; }
    static Thresholds from(const std::array<double, 6>& v) {
        return {v[0], v[1], v[2], v[3], v[4], v[5]};
    }
};

// tex 1524-1532
bool recoveryRequest(bool owner_available, double v_op, double tau_v);
// tex 1599-1612 (RU = 1 when the owner is unavailable)
double recoveryUrgency(double risk, double v_op, double rel, bool owner_available,
                       const RmfrWeights& w);
// tex 1620-1628
bool failoverCondition(bool owner_available, double ru, double rel, const Thresholds& t);

enum class RecoveryMode { Normal, Delegation, MicroRecovery, Failover };
enum class DelegationKind { None, Standby, Active };

// tex 1630-1651
RecoveryMode recoveryMode(bool B, bool phi, double ru, const Thresholds& t);
DelegationKind delegationKind(double ru, const Thresholds& t);

struct RecoveryControl {      // RCState_{i,e} (tex 755-779)
    uint32_t generation = 0;
    double t_last = -std::numeric_limits<double>::infinity();
    int b = 0;                // non-emergency activations this epoch
    int f = 0;                // emergency failovers this epoch
    bool active = false;
};

// tex 1657-1666
bool allowNonEmergency(const RecoveryControl& rc, double t, double t_cool, int b_max,
                       double deadline);
// tex 1681-1686 (emergency failover bypasses the cooldown)
bool allowEmergency(const RecoveryControl& rc, double t, int b_fail, double deadline);
// tex 1690-1704
int activationBound(int b_max, double epoch_len, double t_cool, int b_fail);

// tex 1714-1730
bool candidateEligible(bool available, bool attested, bool fresh, const Prediction& p,
                       double rel, double c_min, const Thresholds& t);
// tex 1732-1742
double candidateUtility(const Prediction& p, double rel, const RmfrWeights& w);

// tex 2006-2024
double reliabilityUpdate(double rel, bool observed_outage, double v_exec,
                         const RmfrWeights& w);

// ---------------------------------------------------------------------------
// Phase V (tex 2118-2227)
// ---------------------------------------------------------------------------
struct AfltoParams {
    double omega1, omega2;           // score weights, sum 1
    double gamma, alpha_h;           // in (0,1)
    double kappa1, kappa2, kappa3;   // sum 1
    double s_target, ru_target, rel_target;
    double epsilon;                  // deadband >= 0
    std::array<double, 6> mu;        // positive rates
    std::array<double, 6> lower, upper;  // box bounds, lower_v > 0
    double delta_tau;                // > 0
};

struct AfltoState {
    double hist = 1.0;               // Hist_i(0) = 1 (tex 2143)
    Thresholds tau;
};

struct AfltoStep {
    double score, hist_next, fused, error, error_db;
    Thresholds tau_next;
};

// tex 2122-2129
double performanceScore(double v_rec, double rel_next, const AfltoParams& p);
// Full Phase V update (tex 2133-2197).
AfltoStep afltoUpdate(const AfltoState& s, double v_rec, double rel_next, double ru,
                      const AfltoParams& p);
// tex 2200-2221: Euclidean projection onto T.
std::array<double, 6> projectThresholds(const std::array<double, 6>& z, const AfltoParams& p);
// True if tau is in T (within tol).
bool thresholdsFeasible(const std::array<double, 6>& tau, const AfltoParams& p,
                        double tol = 1e-9);

} // namespace plosha

#endif // PLOSHA_PHASES_HPP
