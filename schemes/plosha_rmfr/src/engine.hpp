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

// Calibration fixed before test evaluation (tex 3889-3893): per-primitive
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
struct RunAudit {
    int64_t reports_expected = 0;
    int64_t reports_admitted = 0;
    int64_t duplicates_rejected = 0;
    int64_t auth_failures = 0;
    int64_t stale_checkpoints_rejected = 0;
    int64_t checkpoints_registered = 0;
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
    int64_t lost_not_resent = 0;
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
