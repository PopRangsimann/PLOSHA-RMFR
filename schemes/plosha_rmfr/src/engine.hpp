#ifndef PLOSHA_ENGINE_HPP
#define PLOSHA_ENGINE_HPP

// Discrete-event simulation of one PLOSHA-RMFR run (paper Phases I-V).
// Every cryptographic operation is executed for real. Its service time on the
// simulated clock is the calibrated cost of the primitives it executed
// (CostModel), divided by the executing node's relative speed, so a run is
// reproducible from (seed, calibration). Network delays come from config.hpp.

#include "config.hpp"
#include "crypto.hpp"
#include "metrics.hpp"
#include "phases.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <queue>
#include <random>
#include <string>
#include <set>
#include <vector>

namespace plosha {

// Quantized readings d in [0, D_MAX] taken from plosha_dataset.csv.
class Dataset {
public:
    explicit Dataset(const std::string& csv_path);
    uint32_t value(uint64_t index) const { return values_[index % values_.size()]; }
    size_t size() const { return values_.size(); }

private:
    std::vector<uint32_t> values_;
};

// Calibration fixed before test evaluation (tex 3922-3926): per-primitive
// CPU costs and the Phase III coefficients derived from them on a separate
// development trace. Written once per platform and reused by every
// experiment, so all runs of all experiments share the same cost model.
struct Calibration {
    CostModel model;
    PartitionCosts costs{};
    int paillier_bits = 0;
    // Number of threads measuring concurrently during calibration. Thread CPU
    // time grows under contention (shared cores, SMT, caches, turbo), so the
    // calibration is taken at the concurrency the experiments will run at.
    int load_threads = 1;
    std::string created_utc, host;
};
Calibration calibrate(const PaillierKeyPair& kp, int load_threads = 1);
void writeCalibration(const Calibration& c, const std::string& path);
Calibration readCalibration(const std::string& path);  // throws if invalid
// beta_p, beta_c, beta_s, beta_rec from the cost model (development trace).
PartitionCosts calibrateCosts(const PaillierKeyPair& kp, const CostModel& model);

// Process-wide, read-only inputs shared by all runs.
struct SharedContext {
    const PaillierKeyPair& paillier;
    const Dataset& dataset;
    Calibration cal;
};

// Diagnostic counters a run exposes for verification tests.
// Signed protocol messages. Each serializer writes every field of the tex
// tuple; tests check that changing any field changes the signed bytes.
// DSP_i(t) = (i, e, g, h, m*, {Ref(CP)}, Pred_l, t_exp^del) (tex 1765-1772).
struct DspFields {
    uint32_t i = 0, e = 0, g = 0, m = 0;
    Bytes h;
    std::vector<uint32_t> versions;  // Ref(CP_k) as the registered version of each slot
    double cap = 0, fe = 0, risk = 0;  // Pred_l(t) of the recipient
    double t_exp = 0;
};
Bytes dspMessage(const DspFields& f);
// Delegation credential binding domain, recipient, epoch, generation, key
// version, slots and expiry (tex 1776-1781).
struct DelegationFields {
    uint32_t i = 0, cand = 0, e = 0, g = 0, kv = 0;
    std::vector<uint32_t> slots;
    double t_exp = 0;
};
Bytes delegationCredential(const DelegationFields& f);
// FSM_i(t) = (i, e, g, M, {Ref(CP)}) (tex 1903-1912); Ref(CP) = (k, version, H(CP)).
struct CheckpointRef {
    uint32_t k = 0, version = 0;
    Bytes digest;
};
struct FsmFields {
    uint32_t i = 0, e = 0, g = 0;
    Bytes h;  // manifest digest (M)
    std::vector<CheckpointRef> refs;
};
Bytes fsmMessage(const FsmFields& f);
constexpr size_t kFsmDomainOff = 3, kFsmEpochOff = 7, kFsmGenOff = 11;  // "FSM" i e g ...
// The replacement accepts an FSM only if the KRM signed it for this
// domain-epoch and the current generation.
bool checkFsm(const Bytes& fsm, const Bytes& sig, EVP_PKEY* krm_pub, uint32_t i, uint32_t e, uint32_t g_cur);
// T_i(t) = (i, e, g, Owner, h, C_final, R_final, V_rec, Mode, Rel(t+1),
// RecStatus) (tex 2081-2090); R_final is committed by its size and digest.
struct CommitFields {
    uint32_t i = 0, e = 0, g = 0, owner = 0;
    Bytes h, C, r_digest;
    uint64_t n_r = 0;
    double v_rec = 0, rel = 0;
    uint32_t mode = 0;
    bool complete = false;
};
Bytes commitmentMessage(const CommitFields& f);

// Recipient-side credential check: Valid_rec (tex 2802-2812) and the
// delegation credential (tex 1776-1781). KRM signature, recipient binding,
// current ownership generation, not expired; t_exp is the credential's last
// 8 bytes (microseconds).
enum class CredCheck { Ok, BadSignature, WrongRecipient, StaleGeneration, Expired };
CredCheck checkCredential(const Bytes& msg, const Bytes& sig, EVP_PKEY* krm_pub, size_t recipient_off,
                          size_t gen_off, uint32_t recipient, uint32_t g_cur, double now);
constexpr size_t kDelRecipientOff = 7, kDelGenOff = 15;   // "DEL" i cand e g kv slots t_exp
constexpr size_t kRecRecipientOff = 11, kRecGenOff = 19;  // len "REC" i cand e g kv slots t_exp
// Cloud acceptance of a commitment (tex 2097-2099): KRM signature, the
// finalized generation, and epoch-level uniqueness of (i, e).
enum class CommitCheck { Ok, BadSignature, StaleGeneration, Duplicate };
constexpr size_t kCmtDomainOff = 3, kCmtEpochOff = 7, kCmtGenOff = 11;  // "CMT" i e g ...
CommitCheck checkCommitment(const Bytes& cm, const Bytes& sig, EVP_PKEY* krm_pub, uint32_t g_final,
                            std::set<std::pair<uint32_t, uint32_t>>& accepted);

struct RunAudit {
    int64_t reports_expected = 0;
    int64_t reports_admitted = 0;
    int64_t duplicates_rejected = 0;
    int64_t auth_failures = 0;
    int64_t stale_checkpoints_rejected = 0;
    int64_t checkpoints_registered = 0;
    int64_t max_jobs_before_checkpoint = 0;  // most queued jobs served while a checkpoint job waited
    int64_t slots_closed_early = 0;          // slots closed before a report queued ahead of the close was served
    int64_t failovers = 0;
    int64_t micro_recoveries = 0;
    int64_t delegations_active = 0;
    int64_t delegations_standby = 0;
    int64_t max_activations_per_domain_epoch = 0;
    int64_t activation_bound = 0;
    int64_t domain_epochs = 0;
    int64_t nonzero_sum_errors = 0;
    int64_t decrypted_aggregates = 0;
    int64_t coverage_violations = 0;   // R not subset of E, or duplicate rid
    int64_t infeasible_thresholds = 0;
    int64_t nodes_failed = 0;
    int64_t unauthorized_reports = 0;  // arrived at a node that is not the slot writer
    int64_t range_rejections = 0;
    int64_t no_candidate = 0;          // recovery pending: no eligible candidate
    int64_t gen_violations = 0;        // checkpoint registered under a stale generation
    int64_t sum_checks_complete = 0;   // E_sum checks under full expected coverage
    int64_t unauthorized_unexplained = 0;
    int64_t unauthorized_reassigned = 0;  // rejected at a live node after its slot was reassigned (stale route)
    int64_t lost_not_resent = 0;
    int64_t status_accepted = 0, status_rejected_epoch = 0, status_rejected_replay = 0,
            status_rejected_stale = 0, status_rejected_range = 0;
    int64_t manifests_range_checked = 0;
    int64_t key_rotations_forced = 0;
    int64_t assess_skipped_stable = 0, assess_critical = 0, assess_unavailable = 0;
    int64_t delegation_credentials_issued = 0, delegation_credentials_verified = 0, delegation_stale = 0,
            delegation_expired = 0;
    int64_t failover_inflight_slots = 0;  // delegated slots not yet routed to their delegate, taken over at failover
    int64_t stale_local_resync_skipped = 0;  // rejected checkpoints of stale local state not resent
    int64_t max_domains_taken_over = 0;  // distinct domains failed over to one node within one epoch
    int64_t failbacks = 0;                   // domains returned to their registered node at an epoch start
    int64_t moves_kept = 0;                  // epoch starts with a domain left at the node it was moved to under overload
    int64_t max_domains_owned_at_start = 0;  // most domains planned on one node at an epoch start
    double min_live_exec_fraction = 1.0;  // smallest V_exec used for a node without an outage
    double min_outage_window_s = 1e300;  // shortest time from a recorded outage to its recovery deadline
    int64_t crashes_after_freeze = 0;    // node crashes that found a domain-epoch's state already frozen
    int64_t max_backups_per_node = 0;    // Ref. [37]/[38]: backups designated on one node in one epoch
    int64_t recovery_terminated = 0;   // Active cleared because the operation's target node became unavailable
    int64_t restart_revoked_owner = 0;  // open domain-epochs whose owner restarted without its state
    int64_t restart_revoked_slots = 0;  // slots whose writer restarted without its state
    int64_t lost_in_later_outage = 0;   // lost in a later outage of a node whose earlier outage was restored
    int64_t recovery_creds_verified = 0, recovery_cred_stale = 0, recovery_cred_expired = 0;
    int64_t commitments_verified = 0;
    int64_t sched_latency_below_cpu = 0;  // decision finished sooner than its own CPU time
    int64_t generation_changes = 0;       // sum of the domains' ownership generations at run end
    int64_t lost_outside_moved = 0;  // lost at the failed writer, slot not transferred, resent via U_due
    int64_t replica_reincluded = 0;
    int64_t backup_failovers = 0;      // Ref. [37]/[38]: failovers to the designated replica/standby    // Ref. [37]: reports re-included from the replica       // lost at a crashed writer, slot restored, never resent  // rejected at a slot whose writer never changed
    // Outcome of every outage of a domain-epoch owner (sum = owner_crashes).
    int64_t owner_crashes = 0, owner_crashes_fenced = 0, owner_crashes_undetected = 0,
            owner_crashes_no_candidate = 0, owner_crashes_guard_blocked = 0,
            owner_crashes_unassessed = 0, owner_crashes_unexplained = 0;
    double modeled_cpu_ms = 0;         // CPU charged to the simulated clock (cost model)
    double measured_cpu_ms = 0;        // thread CPU actually spent in crypto-bearing work
};

// Per domain-epoch partitioning record (Exp4 empirical oracle).
struct InstanceRecord {
    int epoch = 0, domain = 0, m = 0;
    double risk = 0, j_obs = 0;
    double c_cp = 0, c_rec = 0;  // measured C^cp(m), C^rec(m) of this instance
    int owner = -1;
    double plan_b = 0;                // b_i(t) used to select m
    double beta_rec = 0;              // per-report reconstruction cost in b_i(t) (ms)
    double per_report = 0;            // per-report cost measured in this instance (ms)
};

class Simulation {
public:
    Simulation(const RunConfig& cfg, const SharedContext& ctx, uint64_t seed);
    ~Simulation();
    // Runs all epochs; returns one metrics record per epoch.
    std::vector<EpochMetrics> run();
    const RunAudit& audit() const { return audit_; }
    const std::vector<InstanceRecord>& instances() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    RunAudit audit_;
};

} // namespace plosha

#endif // PLOSHA_ENGINE_HPP
