#ifndef PLOSHA_ENGINE_HPP
#define PLOSHA_ENGINE_HPP

// Discrete-event simulation of one PLOSHA-RMFR run (paper Phases I-V).
// Every cryptographic operation is executed for real; its measured thread
// CPU time, divided by the executing node's relative speed, is the service
// time on the simulated clock. Network delays come from config.hpp.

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

// Process-wide, read-only inputs shared by all runs.
struct SharedContext {
    const PaillierKeyPair& paillier;
    const Dataset& dataset;
    PartitionCosts costs;  // calibrated before evaluation (tex 3874-3878)
};

// Measures beta_p, beta_c, beta_s, beta_rec on a separate development trace.
PartitionCosts calibrateCosts(const PaillierKeyPair& kp);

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
};

// Per domain-epoch partitioning record (Exp4 empirical oracle).
struct InstanceRecord {
    int epoch = 0, domain = 0, m = 0;
    double risk = 0, j_obs = 0;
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
