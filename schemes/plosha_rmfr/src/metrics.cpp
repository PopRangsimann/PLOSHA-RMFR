#include "metrics.hpp"
#include <numeric>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <cstdlib>

namespace plosha {

void MetricsCollector::recordEpoch(const EpochMetrics& m) {
    epoch_records_.push_back(m);
}

void MetricsCollector::commitRun() {
    if (epoch_records_.empty()) return;
    EpochMetrics mean{};
    double n = static_cast<double>(epoch_records_.size());
    for (const auto& m : epoch_records_) {
        // core
        mean.aggregation_latency_ms    += m.aggregation_latency_ms    / n;
        mean.processing_overhead_ms    += m.processing_overhead_ms    / n;
        mean.energy_joules             += m.energy_joules             / n;
        // recovery
        mean.recovery_latency_ms       += m.recovery_latency_ms       / n;
        mean.recomputation_overhead_ms += m.recomputation_overhead_ms / n;
        mean.reused_microslot_count    += m.reused_microslot_count    / n;
        mean.n_due                     += m.n_due                     / n;
        mean.n_rec                     += m.n_rec                     / n;
        mean.detection_latency_ms      += m.detection_latency_ms      / n;
        mean.ownership_transfer_ms     += m.ownership_transfer_ms     / n;
        mean.key_provisioning_ms       += m.key_provisioning_ms       / n;
        mean.checkpoint_restore_ms     += m.checkpoint_restore_ms     / n;
        // completeness / correctness / availability
        mean.aggregation_completeness  += m.aggregation_completeness  / n;
        mean.v_rec                     += m.v_rec                     / n;
        mean.e_sum                     += m.e_sum                     / n;
        mean.a_complete                += m.a_complete                / n;
        mean.a_service_80              += m.a_service_80              / n;
        mean.a_service_90              += m.a_service_90              / n;
        mean.a_service_95              += m.a_service_95              / n;
        mean.system_availability       += m.system_availability       / n;
        // scheduling
        mean.workload_imbalance        += m.workload_imbalance        / n;
        mean.scheduling_latency_ms     += m.scheduling_latency_ms     / n;
        mean.queue_utilization         += m.queue_utilization         / n;
        mean.state_refresh_ms          += m.state_refresh_ms          / n;
        mean.scheduling_comm_kb        += m.scheduling_comm_kb        / n;
        mean.deadline_miss             += m.deadline_miss             / n;
        // communication decomposition
        mean.communication_overhead_KB += m.communication_overhead_KB / n;
        mean.b_data_KB                 += m.b_data_KB                 / n;
        mean.b_coord_KB                += m.b_coord_KB                / n;
        mean.b_rec_KB                  += m.b_rec_KB                  / n;
        mean.durable_storage_KB        += m.durable_storage_KB        / n;
        mean.checkpoint_registration_ms+= m.checkpoint_registration_ms/ n;
        // cost-aware granularity
        mean.cap_i                     += m.cap_i                     / n;
        mean.risk_i                    += m.risk_i                    / n;
        mean.a_coeff                   += m.a_coeff                   / n;
        mean.b_coeff                   += m.b_coeff                   / n;
        mean.m_star                    += m.m_star                    / n;
        mean.j_obs                     += m.j_obs                     / n;
        mean.g_opt                     += m.g_opt                     / n;
        // misc
        mean.loss_exposure_fraction    += m.loss_exposure_fraction    / n;
        mean.recovery_frequency        += m.recovery_frequency        / n;
    }
    run_means_.push_back(mean);
    epoch_records_.clear();
}

namespace {
void ensureParentDir(const std::string& filepath) {
    auto slash = filepath.rfind('/');
    if (slash != std::string::npos)
        std::filesystem::create_directories(filepath.substr(0, slash));
}

// Helper: add field contributions for one sample into accumulators
#define ACC(field) result.avg_##field += m.field
#define ACC_AS(result_field, src_field) result.result_field += m.src_field

} // namespace

SweepPointResult MetricsCollector::computeAverages(double variable_value) const {
    SweepPointResult result;
    result.variable_value = variable_value;

    const std::vector<EpochMetrics>& src =
        run_means_.empty() ? epoch_records_ : run_means_;
    const bool bessel = !run_means_.empty();
    if (src.empty()) return result;

    double n = static_cast<double>(src.size());

    // --- pass 1: means ---
    for (const auto& m : src) {
        result.avg_aggregation_latency      += m.aggregation_latency_ms;
        result.avg_processing_overhead      += m.processing_overhead_ms;
        result.avg_energy_joules            += m.energy_joules;
        result.avg_recovery_latency         += m.recovery_latency_ms;
        result.avg_recomputation_overhead   += m.recomputation_overhead_ms;
        result.avg_reused_microslot_count   += m.reused_microslot_count;
        result.avg_n_due                    += m.n_due;
        result.avg_n_rec                    += m.n_rec;
        result.avg_detection_latency        += m.detection_latency_ms;
        result.avg_ownership_transfer       += m.ownership_transfer_ms;
        result.avg_key_provisioning         += m.key_provisioning_ms;
        result.avg_checkpoint_restore       += m.checkpoint_restore_ms;
        result.avg_aggregation_completeness += m.aggregation_completeness;
        result.avg_loss_exposure            += m.loss_exposure_fraction;
        result.avg_v_rec                    += m.v_rec;
        result.avg_e_sum                    += m.e_sum;
        result.avg_a_complete               += m.a_complete;
        result.avg_a_service_80             += m.a_service_80;
        result.avg_a_service_90             += m.a_service_90;
        result.avg_a_service_95             += m.a_service_95;
        result.avg_system_availability      += m.system_availability;
        result.avg_workload_imbalance       += m.workload_imbalance;
        result.avg_scheduling_latency       += m.scheduling_latency_ms;
        result.avg_queue_utilization        += m.queue_utilization;
        result.avg_state_refresh_ms         += m.state_refresh_ms;
        result.avg_scheduling_comm_kb       += m.scheduling_comm_kb;
        result.avg_deadline_miss_ratio      += m.deadline_miss;
        result.avg_communication_overhead   += m.communication_overhead_KB;
        result.avg_b_data_KB                += m.b_data_KB;
        result.avg_b_coord_KB               += m.b_coord_KB;
        result.avg_b_rec_KB                 += m.b_rec_KB;
        result.avg_durable_storage_KB       += m.durable_storage_KB;
        result.avg_checkpoint_registration_ms += m.checkpoint_registration_ms;
        result.avg_cap_i                    += m.cap_i;
        result.avg_risk_i                   += m.risk_i;
        result.avg_m_star                   += m.m_star;
        result.avg_j_obs                    += m.j_obs;
        result.avg_g_opt                    += m.g_opt;
        result.avg_recovery_frequency       += m.recovery_frequency;
    }
    result.avg_aggregation_latency      /= n;
    result.avg_processing_overhead      /= n;
    result.avg_energy_joules            /= n;
    result.avg_recovery_latency         /= n;
    result.avg_recomputation_overhead   /= n;
    result.avg_reused_microslot_count   /= n;
    result.avg_n_due                    /= n;
    result.avg_n_rec                    /= n;
    result.avg_detection_latency        /= n;
    result.avg_ownership_transfer       /= n;
    result.avg_key_provisioning         /= n;
    result.avg_checkpoint_restore       /= n;
    result.avg_aggregation_completeness /= n;
    result.avg_loss_exposure            /= n;
    result.avg_v_rec                    /= n;
    result.avg_e_sum                    /= n;
    result.avg_a_complete               /= n;
    result.avg_a_service_80             /= n;
    result.avg_a_service_90             /= n;
    result.avg_a_service_95             /= n;
    result.avg_system_availability      /= n;
    result.avg_workload_imbalance       /= n;
    result.avg_scheduling_latency       /= n;
    result.avg_queue_utilization        /= n;
    result.avg_state_refresh_ms         /= n;
    result.avg_scheduling_comm_kb       /= n;
    result.avg_deadline_miss_ratio      /= n;
    result.avg_communication_overhead   /= n;
    result.avg_b_data_KB                /= n;
    result.avg_b_coord_KB               /= n;
    result.avg_b_rec_KB                 /= n;
    result.avg_durable_storage_KB       /= n;
    result.avg_checkpoint_registration_ms /= n;
    result.avg_cap_i                    /= n;
    result.avg_risk_i                   /= n;
    result.avg_m_star                   /= n;
    result.avg_j_obs                    /= n;
    result.avg_g_opt                    /= n;
    result.avg_recovery_frequency       /= n;

    // --- pass 2: Bessel-corrected std for key reported metrics ---
    if (n > 1.0) {
        double denom = bessel ? (n - 1.0) : n;
        double var_lat=0, var_proc=0, var_energy=0, var_rec=0, var_recomp=0,
               var_reused=0, var_n_due=0, var_n_rec=0,
               var_loss=0, var_v_rec=0, var_e_sum=0,
               var_imb=0, var_sched=0, var_refresh=0, var_rec_lat=0;
        for (const auto& m : src) {
            auto sq = [](double x){ return x*x; };
            var_lat    += sq(m.aggregation_latency_ms    - result.avg_aggregation_latency);
            var_proc   += sq(m.processing_overhead_ms    - result.avg_processing_overhead);
            var_energy += sq(m.energy_joules             - result.avg_energy_joules);
            var_rec    += sq(m.recovery_latency_ms       - result.avg_recovery_latency);
            var_recomp += sq(m.recomputation_overhead_ms - result.avg_recomputation_overhead);
            var_reused += sq(m.reused_microslot_count    - result.avg_reused_microslot_count);
            var_n_due  += sq(m.n_due                     - result.avg_n_due);
            var_n_rec  += sq(m.n_rec                     - result.avg_n_rec);
            var_loss   += sq(m.loss_exposure_fraction    - result.avg_loss_exposure);
            var_v_rec  += sq(m.v_rec                     - result.avg_v_rec);
            var_e_sum  += sq(m.e_sum                     - result.avg_e_sum);
            var_imb    += sq(m.workload_imbalance        - result.avg_workload_imbalance);
            var_sched  += sq(m.scheduling_latency_ms     - result.avg_scheduling_latency);
            var_refresh+= sq(m.state_refresh_ms          - result.avg_state_refresh_ms);
            var_rec_lat+= sq(m.recovery_latency_ms       - result.avg_recovery_latency);
        }
        result.std_aggregation_latency    = std::sqrt(var_lat    / denom);
        result.std_processing_overhead    = std::sqrt(var_proc   / denom);
        result.std_energy_joules          = std::sqrt(var_energy / denom);
        result.std_recovery_latency       = std::sqrt(var_rec    / denom);
        result.std_recomputation_overhead = std::sqrt(var_recomp / denom);
        result.std_reused_microslot_count = std::sqrt(var_reused / denom);
        result.std_n_due                  = std::sqrt(var_n_due  / denom);
        result.std_n_rec                  = std::sqrt(var_n_rec  / denom);
        result.std_loss_exposure          = std::sqrt(var_loss   / denom);
        result.std_v_rec                  = std::sqrt(var_v_rec  / denom);
        result.std_e_sum                  = std::sqrt(var_e_sum  / denom);
        result.std_workload_imbalance     = std::sqrt(var_imb    / denom);
        result.std_scheduling_latency     = std::sqrt(var_sched  / denom);
        result.std_state_refresh_ms       = std::sqrt(var_refresh/ denom);
    }
    return result;
}

void MetricsCollector::reset() {
    epoch_records_.clear();
    run_means_.clear();
}

void MetricsCollector::writeEpochRecordsFile(const std::string& filepath) const {
    ensureParentDir(filepath);
    std::ofstream file(filepath);
    if (!file.is_open()) {
        std::cerr << "[Metrics] ERROR: Cannot open " << filepath << "\n";
        return;
    }
    file << "epoch,aggregation_latency_ms,recovery_latency_ms,"
            "aggregation_completeness,loss_exposure_fraction,"
            "communication_overhead_KB,system_availability,queue_utilization,"
            "recovery_frequency,scheduling_latency_ms,state_refresh_ms,"
            "workload_imbalance,processing_overhead_ms,energy_joules,"
            "scheduling_comm_kb,recomputation_overhead_ms,reused_microslot_count,"
            "n_due,n_rec,v_rec,e_sum,a_complete,deadline_miss\n";
    file << std::fixed << std::setprecision(6);
    const std::vector<EpochMetrics>& src =
        epoch_records_.empty() ? run_means_ : epoch_records_;
    for (size_t i = 0; i < src.size(); ++i) {
        const auto& m = src[i];
        file << i
             << "," << m.aggregation_latency_ms
             << "," << m.recovery_latency_ms
             << "," << m.aggregation_completeness
             << "," << m.loss_exposure_fraction
             << "," << m.communication_overhead_KB
             << "," << m.system_availability
             << "," << m.queue_utilization
             << "," << m.recovery_frequency
             << "," << m.scheduling_latency_ms
             << "," << m.state_refresh_ms
             << "," << m.workload_imbalance
             << "," << m.processing_overhead_ms
             << "," << m.energy_joules
             << "," << m.scheduling_comm_kb
             << "," << m.recomputation_overhead_ms
             << "," << m.reused_microslot_count
             << "," << m.n_due
             << "," << m.n_rec
             << "," << m.v_rec
             << "," << m.e_sum
             << "," << m.a_complete
             << "," << m.deadline_miss
             << "\n";
    }
}

void MetricsCollector::writeRunMetadata(
    const std::string& dir,
    const std::vector<std::pair<std::string, std::string>>& entries) {
    std::string filepath = dir + "/run_metadata.txt";
    ensureParentDir(filepath);
    std::ofstream file(filepath);
    if (!file.is_open()) {
        std::cerr << "[Metrics] ERROR: Cannot open " << filepath << "\n";
        return;
    }
    for (const auto& e : entries) {
        file << e.first << ": " << e.second << "\n";
    }
    std::cout << "[Metrics] Wrote provenance to " << filepath << "\n";
}

void MetricsCollector::writeCSVHeader(std::ofstream& file,
                                       const std::string& variable_name) {
    file << variable_name
         << ",aggregation_latency_ms,std_aggregation_latency"
         << ",recovery_latency_ms,std_recovery_latency"
         << ",aggregation_completeness"
         << ",loss_exposure_fraction,std_loss_exposure"
         << ",communication_overhead_KB"
         << ",b_data_KB,b_coord_KB,b_rec_KB"
         << ",system_availability"
         << ",queue_utilization"
         << ",recovery_frequency"
         << ",energy_joules,std_energy_joules"
         << ",scheduling_comm_kb"
         << ",convergence_time_epochs"
         << ",n_due,n_rec"
         << ",v_rec,std_v_rec"
         << ",e_sum,std_e_sum"
         << ",a_complete,a_service_80,a_service_90,a_service_95"
         << ",deadline_miss_ratio"
         << ",workload_imbalance,std_workload_imbalance"
         << ",scheduling_latency_ms,std_scheduling_latency"
         << "\n";
}

void MetricsCollector::writeCSVRow(std::ofstream& file,
                                    const SweepPointResult& r) {
    file << std::fixed << std::setprecision(6)
         << r.variable_value
         << "," << r.avg_aggregation_latency    << "," << r.std_aggregation_latency
         << "," << r.avg_recovery_latency        << "," << r.std_recovery_latency
         << "," << r.avg_aggregation_completeness
         << "," << r.avg_loss_exposure            << "," << r.std_loss_exposure
         << "," << r.avg_communication_overhead
         << "," << r.avg_b_data_KB << "," << r.avg_b_coord_KB << "," << r.avg_b_rec_KB
         << "," << r.avg_system_availability
         << "," << r.avg_queue_utilization
         << "," << r.avg_recovery_frequency
         << "," << r.avg_energy_joules            << "," << r.std_energy_joules
         << "," << r.avg_scheduling_comm_kb
         << "," << r.convergence_time_epochs
         << "," << r.avg_n_due << "," << r.avg_n_rec
         << "," << r.avg_v_rec << "," << r.std_v_rec
         << "," << r.avg_e_sum << "," << r.std_e_sum
         << "," << r.avg_a_complete
         << "," << r.avg_a_service_80 << "," << r.avg_a_service_90 << "," << r.avg_a_service_95
         << "," << r.avg_deadline_miss_ratio
         << "," << r.avg_workload_imbalance       << "," << r.std_workload_imbalance
         << "," << r.avg_scheduling_latency        << "," << r.std_scheduling_latency
         << "\n";
}

void MetricsCollector::writeResultsFile(const std::string& filepath,
                                         const std::string& variable_name,
                                         const std::vector<SweepPointResult>& results) {
    ensureParentDir(filepath);
    std::ofstream file(filepath);
    if (!file.is_open()) {
        std::cerr << "[Metrics] ERROR: Cannot open " << filepath << "\n";
        return;
    }
    writeCSVHeader(file, variable_name);
    for (const auto& r : results) writeCSVRow(file, r);
    file.close();
    std::cout << "[Metrics] Wrote " << results.size() << " rows to " << filepath << "\n";
}

void MetricsCollector::writeAblationResultsFile(const std::string& filepath,
                                                 const std::vector<AblationRow>& rows) {
    ensureParentDir(filepath);
    std::ofstream file(filepath);
    if (!file.is_open()) {
        std::cerr << "[Metrics] ERROR: Cannot open " << filepath << "\n";
        return;
    }
    file << "variant,scenario,num_sensors"
         << ",aggregation_latency_ms,std_aggregation_latency"
         << ",processing_overhead_ms,std_processing_overhead"
         << ",loss_exposure_fraction,std_loss_exposure"
         << ",energy_joules,std_energy_joules"
         << ",recomputation_overhead_ms,std_recomputation_overhead"
         << ",reused_microslot_count,std_reused_microslot_count"
         << ",n_due,std_n_due"
         << "\n";
    file << std::fixed << std::setprecision(6);
    for (const auto& r : rows) {
        file << r.variant
             << "," << r.scenario
             << "," << r.num_sensors
             << "," << r.aggregation_latency_ms  << "," << r.std_aggregation_latency
             << "," << r.processing_overhead_ms   << "," << r.std_processing_overhead
             << "," << r.loss_exposure_fraction   << "," << r.std_loss_exposure
             << "," << r.energy_joules            << "," << r.std_energy_joules
             << "," << r.recomputation_overhead_ms<< "," << r.std_recomputation_overhead
             << "," << r.reused_microslot_count   << "," << r.std_reused_microslot_count
             << "," << r.n_due                    << "," << r.std_n_due
             << "\n";
    }
    file.close();
    std::cout << "[Metrics] Wrote " << rows.size() << " ablation rows to " << filepath << "\n";
}

void MetricsCollector::writeSchedulingResultsFile(const std::string& filepath,
                                                   const std::string& variable_name,
                                                   const std::vector<SweepPointResult>& results) {
    ensureParentDir(filepath);
    std::ofstream file(filepath);
    if (!file.is_open()) {
        std::cerr << "[Metrics] ERROR: Cannot open " << filepath << "\n";
        return;
    }
    file << variable_name
         << ",scheduling_latency_ms,std_scheduling_latency_ms"
         << ",state_refresh_ms,std_state_refresh_ms"
         << ",workload_imbalance,std_workload_imbalance"
         << ",scheduling_comm_kb,convergence_time_epochs"
         << ",deadline_miss_ratio\n";
    for (const auto& r : results) {
        file << std::fixed << std::setprecision(6)
             << r.variable_value
             << "," << r.avg_scheduling_latency   << "," << r.std_scheduling_latency
             << "," << r.avg_state_refresh_ms      << "," << r.std_state_refresh_ms
             << "," << r.avg_workload_imbalance    << "," << r.std_workload_imbalance
             << "," << r.avg_scheduling_comm_kb
             << "," << r.convergence_time_epochs
             << "," << r.avg_deadline_miss_ratio
             << "\n";
    }
    file.close();
    std::cout << "[Metrics] Wrote " << results.size() << " scheduling rows to " << filepath << "\n";
}

} // namespace plosha
