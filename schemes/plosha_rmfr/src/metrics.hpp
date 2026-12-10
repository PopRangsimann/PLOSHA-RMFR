#ifndef PLOSHA_METRICS_HPP
#define PLOSHA_METRICS_HPP

#include <string>
#include <vector>
#include <fstream>
#include <utility>

namespace plosha {

// One row of metrics collected per epoch
struct EpochMetrics {
    // --- core aggregation ---
    double aggregation_latency_ms = 0.0;
    double processing_overhead_ms = 0.0;
    double energy_joules = 0.0;

    // --- fault recovery (Exp1 / Exp3) ---
    double recovery_latency_ms = 0.0;
    double recomputation_overhead_ms = 0.0;
    double reused_microslot_count = 0.0;
    double n_due = 0.0;          // N_due: slots scheduled before failure (Exp1 G_reuse denominator)
    double n_rec = 0.0;          // N_rec = N_due - N_cp (Exp3 reconstruction workload)
    // decomposed recovery latency (Exp3)
    double detection_latency_ms = 0.0;
    double ownership_transfer_ms = 0.0;
    double key_provisioning_ms = 0.0;
    double checkpoint_restore_ms = 0.0;

    // --- completeness / correctness / availability (Exp6) ---
    double aggregation_completeness = 0.0;
    double v_rec = 0.0;          // post-recovery completeness V_i^rec
    double e_sum = 0.0;          // |Dec(C_final) - sum(d_rid)|
    double a_complete = 0.0;     // A_complete: authenticated full result before deadline
    double a_service_80 = 0.0;   // A_service at tau_app=0.80
    double a_service_90 = 0.0;   // A_service at tau_app=0.90
    double a_service_95 = 0.0;   // A_service at tau_app=0.95
    double system_availability = 0.0;

    // --- scheduling (Exp2) ---
    double workload_imbalance = 0.0;
    double scheduling_latency_ms = 0.0;
    double queue_utilization = 0.0;
    double state_refresh_ms = 0.0;
    double scheduling_comm_kb = 0.0;
    double deadline_miss = 0.0;  // 1.0 if epoch missed deadline, else 0.0

    // --- communication decomposition (Exp5) ---
    double communication_overhead_KB = 0.0;
    double b_data_KB = 0.0;      // encrypted report transmission
    double b_coord_KB = 0.0;     // checkpointing + control messages
    double b_rec_KB = 0.0;       // recovery-state retrieval + retransmissions
    double durable_storage_KB = 0.0;
    double checkpoint_registration_ms = 0.0;

    // --- cost-aware granularity (Exp4) ---
    double cap_i = 0.0;          // predicted capacity Cap_i(t+1)
    double risk_i = 0.0;         // operational risk Risk_i(t)
    double a_coeff = 0.0;        // checkpoint cost coefficient a_i(t)
    double b_coeff = 0.0;        // reconstruction cost coefficient b_i(t)
    double m_star = 0.0;         // selected micro-slot count m*
    double j_obs = 0.0;          // measured cost J_obs(m*)
    double g_opt = 0.0;          // empirical optimality gap G_opt

    // --- misc ---
    double loss_exposure_fraction = 0.0;
    double recovery_frequency = 0.0;
};

// Averaged metrics written as one CSV row per sweep point
struct SweepPointResult {
    double variable_value = 0.0;

    // core
    double avg_aggregation_latency = 0.0;  double std_aggregation_latency = 0.0;
    double avg_processing_overhead = 0.0;  double std_processing_overhead = 0.0;
    double avg_energy_joules = 0.0;        double std_energy_joules = 0.0;

    // recovery (Exp1/Exp3)
    double avg_recovery_latency = 0.0;     double std_recovery_latency = 0.0;
    double avg_recomputation_overhead = 0.0; double std_recomputation_overhead = 0.0;
    double avg_reused_microslot_count = 0.0; double std_reused_microslot_count = 0.0;
    double avg_n_due = 0.0;                double std_n_due = 0.0;
    double avg_n_rec = 0.0;                double std_n_rec = 0.0;
    double avg_detection_latency = 0.0;    double std_detection_latency = 0.0;
    double avg_ownership_transfer = 0.0;   double std_ownership_transfer = 0.0;
    double avg_key_provisioning = 0.0;     double std_key_provisioning = 0.0;
    double avg_checkpoint_restore = 0.0;   double std_checkpoint_restore = 0.0;

    // completeness/correctness/availability (Exp6)
    double avg_aggregation_completeness = 0.0;
    double avg_loss_exposure = 0.0;        double std_loss_exposure = 0.0;
    double avg_v_rec = 0.0;                double std_v_rec = 0.0;
    double avg_e_sum = 0.0;                double std_e_sum = 0.0;
    double avg_a_complete = 0.0;
    double avg_a_service_80 = 0.0;
    double avg_a_service_90 = 0.0;
    double avg_a_service_95 = 0.0;
    double avg_system_availability = 0.0;

    // scheduling (Exp2)
    double avg_workload_imbalance = 0.0;   double std_workload_imbalance = 0.0;
    double avg_scheduling_latency = 0.0;   double std_scheduling_latency = 0.0;
    double avg_queue_utilization = 0.0;
    double avg_state_refresh_ms = 0.0;     double std_state_refresh_ms = 0.0;
    double avg_scheduling_comm_kb = 0.0;
    double avg_deadline_miss_ratio = 0.0;
    double convergence_time_epochs = 0.0;
    double avg_recovery_frequency = 0.0;

    // communication decomposition (Exp5)
    double avg_communication_overhead = 0.0;
    double avg_b_data_KB = 0.0;
    double avg_b_coord_KB = 0.0;
    double avg_b_rec_KB = 0.0;
    double avg_durable_storage_KB = 0.0;
    double avg_checkpoint_registration_ms = 0.0;

    // cost-aware granularity (Exp4)
    double avg_cap_i = 0.0;
    double avg_risk_i = 0.0;
    double avg_m_star = 0.0;
    double avg_j_obs = 0.0;
    double avg_g_opt = 0.0;
};

class MetricsCollector {
public:
    // Record one epoch's metrics
    void recordEpoch(const EpochMetrics& m);

    // Close one independent run: average current epoch_records_ into run_means_,
    // then clear epoch_records_ for the next run.
    void commitRun();

    // Compute averages; if commitRun() was called, std is Bessel-corrected
    // across run means rather than pooled over all epochs.
    SweepPointResult computeAverages(double variable_value) const;

    // Reset for next sweep point
    void reset();

    // Write results.csv header
    static void writeCSVHeader(std::ofstream& file, const std::string& variable_name);

    // Write one row to results.csv
    static void writeCSVRow(std::ofstream& file, const SweepPointResult& result);

    // Convenience: write full results file for an experiment
    static void writeResultsFile(const std::string& filepath,
                                  const std::string& variable_name,
                                  const std::vector<SweepPointResult>& results);

    // Get raw records for variance computation
    const std::vector<EpochMetrics>& getRecords() const { return epoch_records_; }

    // Audit trail: dump every recorded epoch as one CSV row, so the mean/std
    // reported in results.csv can be checked against the underlying
    // distribution. Called per sweep point, before reset() destroys the data.
    void writeEpochRecordsFile(const std::string& filepath) const;

    // Provenance: write a run_metadata.txt of key:value lines next to a
    // results.csv, recording what produced it (commit, host, native vs SGX,
    // effective parameters). Entries are ordered as given.
    static void writeRunMetadata(const std::string& dir,
                                 const std::vector<std::pair<std::string, std::string>>& entries);

    // Write ablation results (variant column format)
    struct AblationRow {
        std::string variant;
        std::string scenario;        // "sweep" (failure-free) or "scenB_25"/"scenB_50"/"scenB_75"
        double num_sensors;
        double aggregation_latency_ms;
        double std_aggregation_latency;
        double processing_overhead_ms;
        double std_processing_overhead;
        double loss_exposure_fraction;
        double std_loss_exposure;
        double energy_joules;
        double std_energy_joules;
        double recomputation_overhead_ms;
        double std_recomputation_overhead;
        double reused_microslot_count;
        double std_reused_microslot_count;
        double n_due;                // N_due for G_reuse = reused/n_due
        double std_n_due;
    };
    static void writeAblationResultsFile(const std::string& filepath,
                                          const std::vector<AblationRow>& rows);

    // Write scheduling results (2-metric format)
    static void writeSchedulingResultsFile(const std::string& filepath,
                                            const std::string& variable_name,
                                            const std::vector<SweepPointResult>& results);

private:
    std::vector<EpochMetrics> epoch_records_;
    std::vector<EpochMetrics> run_means_; // one entry per commitRun() call
};

} // namespace plosha

#endif // PLOSHA_METRICS_HPP
