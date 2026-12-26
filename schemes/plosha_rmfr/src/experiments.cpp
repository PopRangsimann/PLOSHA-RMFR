#include "experiments.hpp"

#include "metrics.hpp"
#include "provenance.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <tuple>

namespace plosha {

namespace {

std::string num(double v) {
    std::ostringstream s;
    s << v;
    return s.str();
}

struct Variant {
    std::string name;
    SlotPolicy policy;
    int fixed_m;
    bool dmc;
    Recovery recovery = Recovery::Rmfr;
};

// Exp1 (tex 3963-3982).
const std::vector<Variant> kExp1Variants = {
    {"flat_epoch", SlotPolicy::Fixed, 1, false},
    {"fixed_slot", SlotPolicy::Fixed, FIXED_M, false},
    {"adaptive_slot", SlotPolicy::Adaptive, FIXED_M, false},
    {"fixed_dmc", SlotPolicy::Fixed, FIXED_M, true},
    {"full_plosha", SlotPolicy::Adaptive, FIXED_M, true},
};
// Exp3/5/6 internal variants (tex 4132-4141, 4329, 4400).
const std::vector<Variant> kRmfrVariants = {
    {"rmfr_nodmc", SlotPolicy::Adaptive, FIXED_M, false},
    {"fixed_dmc", SlotPolicy::Fixed, FIXED_M, true},
    {"full_rmfr", SlotPolicy::Adaptive, FIXED_M, true},
    // External baselines with their native recovery (tex 4132-4149, 4328, 4398).
    {"ref24_ppda", SlotPolicy::Fixed, 1, false, Recovery::Ref24},
    {"ref37_ftws", SlotPolicy::Fixed, 1, false, Recovery::Ref37},
    {"ref38_ftsec", SlotPolicy::Fixed, REF38_SYNC_SLOTS, true, Recovery::Ref38},
};

RunConfig base(const CliOptions& o, int sensors, int nodes) {
    RunConfig c;
    c.num_sensors = sensors;
    c.num_fog_nodes = nodes;
    c.num_epochs = o.epochs;
    c.dataset_path = o.dataset_path;
    return c;
}
void apply(RunConfig& c, const Variant& v) {
    c.variant = v.name;
    c.slot_policy = v.policy;
    c.fixed_m = v.fixed_m;
    c.dmc = v.dmc;
    c.recovery = v.recovery;
}

std::vector<int> sensorSweep(bool smoke) {
    if (smoke) return {500, 1000};
    return {500, 1000, 2500, 5000, 7500, 10000};
}
std::vector<int> failureCounts(bool smoke) {
    if (smoke) return {1, 2};
    return {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};  // 2%-20% of 50 nodes
}

}  // namespace

std::string SweepPoint::variant() const {
    for (auto& l : labels)
        if (l.first == "variant") return l.second;
    return "";
}

uint64_t runSeed(int r) {
    uint64_t x = 0x504C4F5348410000ULL + static_cast<uint64_t>(r);
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return x;
}

std::string experimentDir(int e) {
    switch (e) {
    case 1: return "exp1_ablation";
    case 2: return "exp2_scheduling";
    case 3: return "exp3_recovery";
    case 4: return "exp4_granularity";
    case 5: return "exp5_communication";
    case 6: return "exp6_completeness";
    }
    throw std::invalid_argument("experiment must be 1-6");
}

std::vector<SweepPoint> experimentPoints(int e, const CliOptions& o) {
    std::vector<SweepPoint> pts;
    const bool sm = o.smoke;
    const int big_s = sm ? 1000 : 5000, big_n = sm ? 10 : 50;
    switch (e) {
    case 1:
        // Scenario A: failure-free sensor sweep, 100 sensors per node.
        for (const auto& v : kExp1Variants)
            for (int s : sensorSweep(sm)) {
                SweepPoint p;
                p.cfg = base(o, s, s / SENSORS_PER_NODE);
                apply(p.cfg, v);
                p.labels = {{"scenario", "A"}, {"variant", v.name}, {"sensors", num(s)},
                            {"fog_nodes", num(s / SENSORS_PER_NODE)}, {"failure_fraction", "none"}};
                pts.push_back(p);
            }
        // Scenario B: 1000 sensors, 10 nodes, one node fails at 25/50/75%.
        for (const auto& v : kExp1Variants)
            for (double f : {0.25, 0.50, 0.75}) {
                SweepPoint p;
                p.cfg = base(o, 1000, 10);
                apply(p.cfg, v);
                p.cfg.failures_per_epoch = 1;
                p.cfg.failure_fraction = f;
                p.labels = {{"scenario", "B"}, {"variant", v.name}, {"sensors", "1000"},
                            {"fog_nodes", "10"}, {"failure_fraction", num(f)}};
                pts.push_back(p);
            }
        break;
    case 2: {
        // 5-100 nodes, 100 sensors/node, 5:1, burst x1.5 from epoch 12,
        // 20% of nodes degraded from epoch 21 (tex 4059-4065).
        const std::vector<int> fog = sm ? std::vector<int>{5, 10} : std::vector<int>{5, 10, 25, 50, 75, 100};
        const std::vector<std::pair<std::string, Scheduler>> sch = {
            {"plosha", Scheduler::Plosha}, {"reactive", Scheduler::Reactive}, {"norisk", Scheduler::NoRisk},
            {"ref22_feddqn", Scheduler::Ref22}, {"ref37_ftws", Scheduler::Ref37}, {"ref38_ftsec", Scheduler::Ref38}};
        for (auto& [name, s] : sch)
            for (int n : fog) {
                SweepPoint p;
                p.cfg = base(o, n * SENSORS_PER_NODE, n);
                p.cfg.variant = name;
                p.cfg.scheduler = s;
                p.cfg.burst_from_epoch = std::min(12, o.epochs - 1);
                p.cfg.burst_multiplier = 1.5;
                p.cfg.degrade_from_epoch = std::min(21, o.epochs - 1);
                p.cfg.degrade_node_fraction = 0.20;
                p.cfg.degrade_speed_multiplier = 0.25;
                p.labels = {{"scenario", "A"}, {"variant", name}, {"fog_nodes", num(n)},
                            {"sensors", num(n * SENSORS_PER_NODE)}};
                pts.push_back(p);
            }
        break;
    }
    case 3:
        for (bool rt : {true, false})
            for (const auto& v : kRmfrVariants) {
                // Scenario A: 5000 sensors, 50 nodes, 1-10 failures at mid-epoch.
                for (int f : failureCounts(sm)) {
                    SweepPoint p;
                    p.cfg = base(o, big_s, big_n);
                    apply(p.cfg, v);
                    p.cfg.retransmission = rt;
                    p.cfg.failures_per_epoch = f;
                    p.cfg.failure_fraction = 0.5;
                    p.labels = {{"scenario", "A"}, {"variant", v.name}, {"retransmission", rt ? "on" : "off"},
                                {"failures", num(f)}, {"failure_ratio", num(static_cast<double>(f) / big_n)},
                                {"failure_fraction", "0.5"}};
                    pts.push_back(p);
                }
                // Scenario B: 10 nodes, one failure at 25/50/75%.
                for (double fr : {0.25, 0.50, 0.75}) {
                    SweepPoint p;
                    p.cfg = base(o, 1000, 10);
                    apply(p.cfg, v);
                    p.cfg.retransmission = rt;
                    p.cfg.failures_per_epoch = 1;
                    p.cfg.failure_fraction = fr;
                    p.labels = {{"scenario", "B"}, {"variant", v.name}, {"retransmission", rt ? "on" : "off"},
                                {"failures", "1"}, {"failure_ratio", "0.1"}, {"failure_fraction", num(fr)}};
                    pts.push_back(p);
                }
            }
        break;
    case 4: {
        // Operating conditions (tex 4250-4254), 1000 sensors / 10 nodes.
        struct Cond {
            const char* name;
            double burst, speed, rel;
            int failures;
        };
        const std::vector<Cond> conds = {{"stable", 1.0, 1.0, 1.0, 0},
                                         {"burst", 1.5, 1.0, 1.0, 0},
                                         {"elevated_risk", 1.0, 1.0, 0.5, 1},
                                         {"reduced_capacity", 1.0, 0.5, 1.0, 0},
                                         {"overload_failure", 1.5, 0.5, 1.0, 1}};
        const int m_hi = sm ? M_MAX : M_MAX_SENSITIVITY;
        for (const auto& c : conds) {
            if (sm && std::string(c.name) != "stable" && std::string(c.name) != "overload_failure") continue;
            auto mk = [&](const std::string& pol, SlotPolicy sp, int m) {
                SweepPoint p;
                p.cfg = base(o, 1000, 10);
                p.cfg.variant = pol;
                p.cfg.slot_policy = sp;
                p.cfg.fixed_m = m;
                p.cfg.dmc = true;
                if (c.burst != 1.0) {
                    p.cfg.burst_from_epoch = 0;
                    p.cfg.burst_multiplier = c.burst;
                }
                p.cfg.speed_multiplier = c.speed;
                p.cfg.initial_reliability = c.rel;
                p.cfg.failures_per_epoch = c.failures;
                p.cfg.failure_fraction = 0.5;
                p.labels = {{"scenario", "A"}, {"condition", c.name}, {"variant", pol},
                            {"fixed_m", sp == SlotPolicy::Fixed ? num(m) : "auto"}};
                pts.push_back(p);
            };
            for (int m = 1; m <= m_hi; ++m) mk("fixed", SlotPolicy::Fixed, m);
            mk("risk_only", SlotPolicy::RiskOnly, FIXED_M);
            mk("adaptive", SlotPolicy::Adaptive, FIXED_M);
        }
        break;
    }
    case 5:
        for (const auto& v : kRmfrVariants) {
            for (int s : sensorSweep(sm)) {
                SweepPoint p;
                p.cfg = base(o, s, s / SENSORS_PER_NODE);
                apply(p.cfg, v);
                p.labels = {{"scenario", "A"}, {"variant", v.name}, {"sensors", num(s)},
                            {"fog_nodes", num(s / SENSORS_PER_NODE)}, {"failures", "0"}, {"failure_ratio", "0"}};
                pts.push_back(p);
            }
            for (int f : failureCounts(sm)) {
                SweepPoint p;
                p.cfg = base(o, big_s, big_n);
                apply(p.cfg, v);
                p.cfg.failures_per_epoch = f;
                p.cfg.failure_fraction = 0.5;
                p.labels = {{"scenario", "B"}, {"variant", v.name}, {"sensors", num(big_s)},
                            {"fog_nodes", num(big_n)}, {"failures", num(f)},
                            {"failure_ratio", num(static_cast<double>(f) / big_n)}};
                pts.push_back(p);
            }
        }
        break;
    case 6:
        for (const auto& v : kRmfrVariants)
            for (int f : failureCounts(sm)) {
                SweepPoint p;
                p.cfg = base(o, big_s, big_n);
                apply(p.cfg, v);
                p.cfg.failures_per_epoch = f;
                p.cfg.failure_fraction = 0.5;
                p.cfg.disruption_fraction = EXP6_DISRUPTION_PROB;
                p.labels = {{"scenario", "A"}, {"variant", v.name}, {"failures", num(f)},
                            {"failure_ratio", num(static_cast<double>(f) / big_n)}};
                pts.push_back(p);
            }
        break;
    default:
        throw std::invalid_argument("experiment must be 1-6");
    }
    if (!o.variant.empty()) {
        std::vector<SweepPoint> kept;
        for (auto& p : pts)
            if (p.variant() == o.variant) kept.push_back(p);
        if (kept.empty()) throw std::invalid_argument("no sweep point has variant " + o.variant);
        pts = kept;
    }
    return pts;
}

std::vector<ResultSpec> experimentResults(int e) {
    switch (e) {
    case 1:
        return {{"results_scalability.csv", "A",
                 {"aggregation_latency_ms", "inclusion_latency_ms", "cpu_ms", "fog_cpu_ms", "krm_cpu_ms",
                  "checkpoint_cpu_ms", "checkpoint_bytes", "m_selected", "e_sum"}},
                {"results_failure.csv", "B",
                 {"aggregation_latency_ms", "cpu_ms", "checkpoint_cpu_ms", "checkpoint_bytes", "g_reuse",
                  "n_due", "n_cp", "n_rec", "n_rec_success", "v_rec", "m_selected", "e_sum"}}};
    case 2:
        return {{"results.csv", "",
                 {"workload_imbalance", "scheduling_latency_ms", "scheduler_cpu_ms", "training_cpu_ms",
                  "queue_occupancy", "migrations", "deadline_miss_ratio", "delegations_active",
                  "delegations_standby", "failovers", "e_sum"}}};
    case 3:
        return {{"results_failure_rate.csv", "A",
                 {"detection_latency_ms", "ownership_latency_ms", "key_provisioning_latency_ms",
                  "restore_latency_ms", "reconstruction_latency_ms", "recovery_latency_ms",
                  "recovery_deadline_miss", "n_due", "n_cp", "n_rec", "n_rec_success", "v_target", "v_rec",
                  "e_sum"}},
                {"results_crash_timing.csv", "B",
                 {"detection_latency_ms", "ownership_latency_ms", "key_provisioning_latency_ms",
                  "restore_latency_ms", "reconstruction_latency_ms", "recovery_latency_ms",
                  "recovery_deadline_miss", "n_due", "n_cp", "n_rec", "n_rec_success", "v_target", "v_rec",
                  "e_sum"}}};
    case 4:
        return {{"results.csv", "",
                 {"plan_cap", "plan_risk", "plan_a", "plan_b", "m_selected", "c_cp", "c_rec", "j_obs", "j_pred",
                  "selection_latency_ms", "checkpoint_bytes", "e_sum"}}};
    case 5:
        return {{"results_sensors.csv", "A",
                 {"b_data", "b_coord", "b_rec", "b_total", "storage_bytes", "registration_latency_ms",
                  "krm_cpu_ms", "bytes_per_included_report", "checkpoint_bytes", "e_sum"}},
                {"results_recovery.csv", "B",
                 {"b_data", "b_coord", "b_rec", "b_total", "storage_bytes", "registration_latency_ms",
                  "krm_cpu_ms", "bytes_per_included_report", "checkpoint_bytes", "e_sum"}}};
    case 6:
        return {{"results.csv", "",
                 {"v_rec", "e_sum", "a_complete", "a_service_090", "a_service_095", "a_service_100",
                  "frac_complete", "frac_partial_accepted_090", "frac_partial_accepted_095",
                  "frac_partial_accepted_100", "frac_partial_rejected_090", "frac_partial_rejected_095",
                  "frac_partial_rejected_100", "frac_uncommitted"}}};
    }
    throw std::invalid_argument("experiment must be 1-6");
}

namespace {

struct RunOutput {
    std::vector<EpochMetrics> epochs;
    RunAudit audit;
    std::vector<InstanceRecord> instances;
};

// Hard checks every run must pass; a violation aborts the experiment.
constexpr double kModelRatioMin = 0.5, kModelRatioMax = 1.25;

void checkAudit(const RunAudit& a, const RunConfig& c, const std::string& where) {
    auto fail = [&](const std::string& what) {
        throw std::runtime_error("hard check failed (" + where + "): " + what);
    };
    if (a.nonzero_sum_errors != 0) fail("E_sum != 0 for " + std::to_string(a.nonzero_sum_errors) + " aggregates");
    if (c.verify_decrypt && a.decrypted_aggregates != a.domain_epochs) fail("not every aggregate was decrypted");
    if (a.coverage_violations != 0) fail("coverage invariant violated");
    if (a.auth_failures != 0) fail("authentic reports failed verification");
    if (a.range_rejections != 0) fail("in-range readings rejected");
    if (a.infeasible_thresholds != 0) fail("AFLTO thresholds left T");
    if (a.gen_violations != 0) fail("stale generation registered");
    if (a.max_activations_per_domain_epoch > a.activation_bound)
        fail("activations exceed the Phase IV bound");
    if (a.reports_admitted > a.reports_expected) fail("more admissions than expected reports");
    if (c.failures_per_epoch == 0 && a.nodes_failed != 0) fail("failure injected in a failure-free run");
    if (c.failures_per_epoch > 0 && a.nodes_failed != static_cast<int64_t>(c.failures_per_epoch) * c.num_epochs)
        fail("failure schedule not applied");
    if (c.failures_per_epoch > 0 && a.failovers == 0) fail("failures injected but no failover happened");
    if (c.failures_per_epoch == 0 && c.disruption_fraction == 0.0 && a.checkpoints_registered == 0)
        fail("no checkpoint registered");
    if (a.unauthorized_unexplained != 0)
        fail(std::to_string(a.unauthorized_unexplained) + " reports rejected at a slot whose writer never changed");
    if (c.retransmission && a.lost_not_resent != 0)
        fail(std::to_string(a.lost_not_resent) + " reports lost at a crashed writer were never resent after restore");
    if (a.owner_crashes != a.owner_crashes_fenced + a.owner_crashes_undetected + a.owner_crashes_no_candidate +
                              a.owner_crashes_guard_blocked + a.owner_crashes_unassessed + a.owner_crashes_unexplained)
        fail("owner outage outcomes do not add up");
    if (a.owner_crashes_unexplained != 0)
        fail(std::to_string(a.owner_crashes_unexplained) +
             " owner outages assessed but neither failed over nor blocked by a guard or missing candidate");
    // Status reports (tex 848-866): honest nodes never replay or send
    // out-of-range values, and the KRM must accept their reports.
    if (c.num_epochs > 0 && a.status_accepted == 0) fail("no status report accepted");
    if (a.status_rejected_replay != 0) fail("honest status reports rejected as replays");
    if (a.status_rejected_range != 0) fail("honest status reports rejected as out of range");
    // Every manifest passes |E| d_max < n_P and every finalized domain-epoch
    // is a commitment the cloud verified (tex 2625-2634, 2097-2099).
    if (a.manifests_range_checked != a.domain_epochs)
        fail("range check ran for " + std::to_string(a.manifests_range_checked) + " of " +
             std::to_string(a.domain_epochs) + " manifests");
    if (a.commitments_verified != a.domain_epochs)
        fail("cloud verified " + std::to_string(a.commitments_verified) + " of " +
             std::to_string(a.domain_epochs) + " commitments");
    // Delegation and recovery credentials are checked by their recipients.
    if (a.delegation_credentials_verified + a.delegation_stale + a.delegation_expired >
        a.delegation_credentials_issued)
        fail("more delegation credentials checked than issued");
    if (a.delegations_active > 0 && a.delegation_credentials_issued == 0)
        fail("active delegation without a credential");
    if (a.generation_changes != a.failovers + a.failbacks)
        fail("ownership generation changed " + std::to_string(a.generation_changes) + " times for " +
             std::to_string(a.failovers) + " failovers and " + std::to_string(a.failbacks) + " returns");
    if (a.sched_latency_below_cpu != 0)
        fail(std::to_string(a.sched_latency_below_cpu) + " scheduling decisions finished before their own CPU time");
    if (a.failovers > 0 && a.recovery_creds_verified == 0) fail("failovers without a verified recovery credential");
    // The cost model drives the simulated clock; it must account for the CPU
    // the run actually spent (a stale or foreign calibration file fails here).
    if (a.measured_cpu_ms > 50.0) {
        const double ratio = a.modeled_cpu_ms / a.measured_cpu_ms;
        if (ratio < kModelRatioMin || ratio > kModelRatioMax)
            fail("cost model accounts for " + std::to_string(ratio) +
                 " of measured CPU (calibration file does not match this machine or this load?"
                 " Calibrate with --calibrate at the same --threads and run one plosha_rmfr process at a time)");
    }
}

std::vector<RunOutput> runPoint(const SweepPoint& p, const CliOptions& o, const SharedContext& ctx) {
    std::vector<RunOutput> out(static_cast<size_t>(o.runs));
    std::atomic<int> next{0};
    std::mutex err_mu;
    std::string err;
    int threads = o.threads > 0 ? o.threads : static_cast<int>(std::thread::hardware_concurrency());
    threads = std::max(1, std::min(threads, o.runs));
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t)
        pool.emplace_back([&]() {
            for (;;) {
                const int r = next++;
                if (r >= o.runs) return;
                try {
                    Simulation sim(p.cfg, ctx, runSeed(r));
                    out[r].epochs = sim.run();
                    out[r].audit = sim.audit();
                    out[r].instances = sim.instances();
                } catch (const std::exception& ex) {
                    std::lock_guard<std::mutex> g(err_mu);
                    if (err.empty()) err = "run " + std::to_string(r) + ": " + ex.what();
                    next = o.runs;
                }
            }
        });
    for (auto& t : pool) t.join();
    if (!err.empty()) throw std::runtime_error(err);
    return out;
}

std::string labelText(const SweepPoint& p) {
    std::string s;
    for (auto& l : p.labels) s += (s.empty() ? "" : " ") + l.first + "=" + l.second;
    return s;
}

const char* kAuditCols[] = {"reports_expected", "reports_admitted", "duplicates_rejected", "auth_failures",
                            "stale_checkpoints_rejected", "checkpoints_registered", "failovers",
                            "micro_recoveries", "delegations_active", "delegations_standby",
                            "max_activations_per_domain_epoch", "activation_bound", "domain_epochs",
                            "nonzero_sum_errors", "decrypted_aggregates", "coverage_violations",
                            "infeasible_thresholds", "nodes_failed", "unauthorized_reports",
                            "range_rejections", "no_candidate", "gen_violations", "sum_checks_complete",
                            "unauthorized_unexplained", "lost_not_resent", "replica_reincluded", "backup_failovers", "owner_crashes", "owner_crashes_fenced",
                            "owner_crashes_undetected", "owner_crashes_no_candidate",
                            "owner_crashes_guard_blocked", "owner_crashes_unassessed",
                            "owner_crashes_unexplained", "status_accepted", "status_rejected_epoch",
                            "status_rejected_replay", "status_rejected_stale", "status_rejected_range",
                            "manifests_range_checked", "key_rotations_forced", "assess_skipped_stable",
                            "assess_critical", "assess_unavailable", "delegation_credentials_issued",
                            "delegation_credentials_verified", "delegation_stale", "delegation_expired",
                            "recovery_creds_verified", "recovery_cred_stale", "recovery_cred_expired",
                            "commitments_verified", "lost_outside_moved", "sched_latency_below_cpu", "generation_changes", "failbacks", "unauthorized_reassigned", "modeled_cpu_us", "measured_cpu_us"};
std::vector<int64_t> auditValues(const RunAudit& a) {
    return {a.reports_expected, a.reports_admitted, a.duplicates_rejected, a.auth_failures,
            a.stale_checkpoints_rejected, a.checkpoints_registered, a.failovers, a.micro_recoveries,
            a.delegations_active, a.delegations_standby, a.max_activations_per_domain_epoch,
            a.activation_bound, a.domain_epochs, a.nonzero_sum_errors, a.decrypted_aggregates,
            a.coverage_violations, a.infeasible_thresholds, a.nodes_failed, a.unauthorized_reports,
            a.range_rejections, a.no_candidate, a.gen_violations, a.sum_checks_complete,
            a.unauthorized_unexplained, a.lost_not_resent, a.replica_reincluded, a.backup_failovers, a.owner_crashes, a.owner_crashes_fenced, a.owner_crashes_undetected,
            a.owner_crashes_no_candidate, a.owner_crashes_guard_blocked, a.owner_crashes_unassessed,
            a.owner_crashes_unexplained, a.status_accepted, a.status_rejected_epoch, a.status_rejected_replay,
            a.status_rejected_stale, a.status_rejected_range, a.manifests_range_checked, a.key_rotations_forced,
            a.assess_skipped_stable, a.assess_critical, a.assess_unavailable, a.delegation_credentials_issued,
            a.delegation_credentials_verified, a.delegation_stale, a.delegation_expired, a.recovery_creds_verified,
            a.recovery_cred_stale, a.recovery_cred_expired, a.commitments_verified, a.lost_outside_moved, a.sched_latency_below_cpu, a.generation_changes, a.failbacks, a.unauthorized_reassigned,
            static_cast<int64_t>(std::llround(a.modeled_cpu_ms * 1000.0)),
            static_cast<int64_t>(std::llround(a.measured_cpu_ms * 1000.0))};
}

std::string costText(const PartitionCosts& c) {
    std::ostringstream s;
    s << std::setprecision(6) << "beta_p=" << c.beta_p << " beta_c=" << c.beta_c << " beta_s=" << c.beta_s
      << " beta_rec=" << c.beta_rec << " c0=" << c.c0 << " (ms)";
    return s.str();
}

std::string hex(const Bytes& b) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (uint8_t x : b) {
        s += d[x >> 4];
        s += d[x & 15];
    }
    return s;
}

// Exp4: empirical oracle and optimality gap (tex 4270-4297). For every
// matched instance (run r, epoch, domain i) the oracle is the fixed m in
// [1, m_max] with the lowest measured J_obs; G_opt compares the policy's
// measured J_obs on the same instance.
using InstanceMap = std::map<std::tuple<int, int, int>, InstanceRecord>;  // (run, epoch, domain)
}  // namespace

double empiricalGap(const InstanceRecord& policy, const std::vector<InstanceRecord>& fixed, int* oracle_m) {
    // tex 4262-4293: J_i^obs(m) = C^cp_i(m) + Risk_i(t) C^rec_i(m) for one
    // instance i, so every m is costed with the same Risk_i(t) (the policy's
    // prediction) and with C^cp, C^rec measured for that m on the matched
    // trace. J_i^obs(m*) is the m = m* member of that set, so G_opt >= 0.
    double best = std::numeric_limits<double>::infinity();
    int best_m = -1;
    double j_star = -1;
    std::set<int> seen;
    for (const InstanceRecord& f : fixed) {
        if (f.epoch != policy.epoch || f.domain != policy.domain)
            throw std::runtime_error("Exp4 oracle mixes instances");
        if (!seen.insert(f.m).second) throw std::runtime_error("Exp4 oracle: duplicate fixed m");
        const double j = f.c_cp + policy.risk * f.c_rec;
        if (f.m == policy.m) j_star = j;
        if (j < best) {
            best = j;
            best_m = f.m;
        }
    }
    if (static_cast<int>(seen.size()) != M_MAX || *seen.begin() != 1 || *seen.rbegin() != M_MAX)
        throw std::runtime_error("Exp4 oracle needs every m in [1, m_max]");
    if (!(best > 0)) throw std::runtime_error("oracle cost must be positive");
    if (j_star < 0) throw std::runtime_error("selected m* outside the fixed-m sweep");
    const double g = (j_star - best) / best;
    if (g < 0) throw std::runtime_error("hard check failed: G_opt < 0");
    if (policy.m == best_m && g != 0.0) throw std::runtime_error("hard check failed: m* = oracle but G_opt != 0");
    if (oracle_m) *oracle_m = best_m;
    return g;
}

namespace {

void writeExp4Gap(const std::string& dir, const std::vector<SweepPoint>& pts,
                  const std::vector<InstanceMap>& inst, int runs) {
    std::map<std::string, std::vector<size_t>> fixed;
    std::map<std::string, std::map<std::string, size_t>> policy;
    for (size_t i = 0; i < pts.size(); ++i) {
        std::string cond, var;
        for (auto& l : pts[i].labels) {
            if (l.first == "condition") cond = l.second;
            if (l.first == "variant") var = l.second;
        }
        if (var == "fixed" && pts[i].cfg.fixed_m <= M_MAX) fixed[cond].push_back(i);
        if (var == "adaptive" || var == "risk_only") policy[cond][var] = i;
    }
    std::ofstream f(dir + "/results_gap.csv");
    if (!f) throw std::runtime_error("cannot write results_gap.csv");
    f << "condition,policy,g_opt,std_g_opt,g_opt_median,g_opt_min,frac_m_equals_oracle,oracle_m_mean,policy_m_mean,instances,runs\n"
      << std::setprecision(10);
    for (auto& [cond, idx] : fixed) {
        if (static_cast<int>(idx.size()) != M_MAX) throw std::runtime_error("oracle needs every m in [1, m_max]");
        for (auto& [pol, pi] : policy[cond]) {
            std::vector<double> run_g;  // run-level mean gap (independent unit)
            std::vector<double> all_g;
            double eq = 0, om = 0, pm = 0;
            int64_t n = 0;
            double g_min = std::numeric_limits<double>::infinity();
            for (int r = 0; r < runs; ++r) {
                double sum = 0;
                int cnt = 0;
                for (auto& [key, rec] : inst[pi]) {
                    if (std::get<0>(key) != r) continue;
                    std::vector<InstanceRecord> fixed_recs;
                    for (size_t fi : idx) {
                        auto it = inst[fi].find(key);
                        if (it == inst[fi].end()) throw std::runtime_error("unmatched Exp4 instance");
                        fixed_recs.push_back(it->second);
                    }
                    int best_m = -1;
                    const double g = empiricalGap(rec, fixed_recs, &best_m);
                    g_min = std::min(g_min, g);
                    sum += g;
                    cnt++;
                    all_g.push_back(g);
                    eq += (rec.m == best_m);
                    om += best_m;
                    pm += rec.m;
                    n++;
                }
                if (cnt == 0) throw std::runtime_error("no Exp4 instances in run");
                run_g.push_back(sum / cnt);
            }
            double mu = 0;
            for (double x : run_g) mu += x;
            mu /= run_g.size();
            double var = 0;
            for (double x : run_g) var += (x - mu) * (x - mu);
            const double sd = run_g.size() > 1 ? std::sqrt(var / (run_g.size() - 1)) : 0.0;
            std::sort(all_g.begin(), all_g.end());
            f << cond << "," << pol << "," << mu << "," << sd << "," << all_g[all_g.size() / 2] << "," << g_min << ","
              << eq / n << "," << om / n << "," << pm / n << "," << n << "," << runs << "\n";
        }
    }
}

}  // namespace

void runExperiment(int e, const CliOptions& o, const SharedContext& ctx) {
    const std::string dir = o.output_dir + "/" + experimentDir(e);
    std::filesystem::create_directories(dir);
    const auto pts = experimentPoints(e, o);
    const auto specs = experimentResults(e);
    std::vector<MetricsCollector> cols(pts.size());
    std::vector<InstanceMap> inst(pts.size());
    std::ofstream audit_f(dir + "/audit.csv");
    std::ofstream epochs_f(dir + "/epoch_records.csv");
    if (!audit_f || !epochs_f) throw std::runtime_error("cannot write to " + dir);
    // Header of the per-epoch records: labels, run, epoch, all result metrics.
    std::set<std::string> rec_metrics;
    for (auto& s : specs) rec_metrics.insert(s.metrics.begin(), s.metrics.end());
    std::vector<std::string> label_names;
    for (auto& p : pts)
        for (auto& l : p.labels)
            if (std::find(label_names.begin(), label_names.end(), l.first) == label_names.end())
                label_names.push_back(l.first);
    for (auto& l : label_names) epochs_f << l << ",";
    epochs_f << "run,epoch";
    for (auto& m : rec_metrics) epochs_f << "," << m;
    epochs_f << "\n" << std::setprecision(10);
    for (auto& l : label_names) audit_f << l << ",";
    audit_f << "run";
    for (const char* c : kAuditCols) audit_f << "," << c;
    audit_f << "\n";

    for (size_t i = 0; i < pts.size(); ++i) {
        const auto& p = pts[i];
        std::cout << "[Exp" << e << "] " << (i + 1) << "/" << pts.size() << " " << labelText(p) << std::flush;
        const auto outs = runPoint(p, o, ctx);
        for (int r = 0; r < o.runs; ++r) {
            checkAudit(outs[r].audit, p.cfg, labelText(p) + " run " + std::to_string(r));
            auto lv = [&](const std::string& name) {
                for (auto& l : p.labels)
                    if (l.first == name) return l.second;
                return std::string();
            };
            for (auto& l : label_names) audit_f << lv(l) << ",";
            audit_f << r;
            const auto av = auditValues(outs[r].audit);
            if (av.size() != std::size(kAuditCols)) throw std::logic_error("audit columns and values differ in count");
            for (int64_t v : av) audit_f << "," << v;
            audit_f << "\n";
            for (size_t ep = 0; ep < outs[r].epochs.size(); ++ep) {
                cols[i].recordEpoch(outs[r].epochs[ep]);
                for (auto& l : label_names) epochs_f << lv(l) << ",";
                epochs_f << r << "," << ep;
                for (auto& m : rec_metrics) {
                    epochs_f << ",";
                    if (outs[r].epochs[ep].has(m)) epochs_f << outs[r].epochs[ep].get(m);
                }
                epochs_f << "\n";
            }
            cols[i].commitRun();
            if (e == 4)
                for (auto& rec : outs[r].instances) inst[i][{r, rec.epoch, rec.domain}] = rec;
        }
        std::cout << " done\n";
    }
    for (auto& s : specs) {
        std::vector<SweepPointResult> rows;
        for (size_t i = 0; i < pts.size(); ++i) {
            bool match = s.scenario.empty();
            for (auto& l : pts[i].labels)
                if (l.first == "scenario" && l.second == s.scenario) match = true;
            if (match) rows.push_back(cols[i].summarize(pts[i].labels));
        }
        if (rows.empty()) continue;  // filtered out by --variant
        MetricsCollector::writeResultsFile(dir + "/" + s.file, s.metrics, rows);
    }
    if (e == 4 && o.variant.empty()) writeExp4Gap(dir, pts, inst, o.runs);
    audit_f.close();
    epochs_f.close();
    if (!audit_f || !epochs_f) throw std::runtime_error("cannot finish writing " + dir);

    // The calibration this run used goes into the signed manifest: the file
    // itself, byte for byte, when one was given, else the one measured at
    // startup. verify_full_run.sh checks it against the tree's own file.
    if (o.calibration_path.empty())
        writeCalibration(ctx.cal, dir + "/calibration.txt");
    else
        std::filesystem::copy_file(o.calibration_path, dir + "/calibration.txt",
                                   std::filesystem::copy_options::overwrite_existing);

    // dir receives the TEE evidence files (snp_report.bin, snp_pubkey.der) on
    // an SEV-SNP guest; see detectExecutionMode().
    auto kv = baseProvenance("paper Exp" + std::to_string(e) + " (" + experimentDir(e) + ")", o, dir);
    kv.emplace_back("sweep_points", std::to_string(pts.size()));
    kv.emplace_back("threads", std::to_string(o.threads));
    kv.emplace_back("calibrated_costs", costText(ctx.cal.costs));
    kv.emplace_back("calibration_created_utc", ctx.cal.created_utc);
    kv.emplace_back("calibration_host", ctx.cal.host);
    kv.emplace_back("calibration_load_threads", std::to_string(ctx.cal.load_threads));
    kv.emplace_back("calibration_source", o.calibration_path.empty() ? "measured at startup" : o.calibration_path);
    {
        std::ostringstream s;
        s << std::setprecision(6);
        for (int i = 0; i < kOpCount; ++i)
            s << (i ? " " : "") << opName(i) << "=" << ctx.cal.model.call_ms[i] << "ms+"
              << ctx.cal.model.byte_ms[i] * 1024.0 << "ms/KiB";
        kv.emplace_back("cost_model", s.str());
    }
    kv.emplace_back("clock", "simulated; service time = calibrated primitive costs / server rate");
    kv.emplace_back("fog_speed_scale", num(FOG_SPEED_SCALE));
    if (e == 6) kv.emplace_back("exp6_disruption_prob", num(EXP6_DISRUPTION_PROB));
    kv.emplace_back("bpv_pool_k", std::to_string(BPV_POOL_SIZE) + "/" + std::to_string(BPV_SUBSET_K));
    kv.emplace_back("epoch_s", num(EPOCH_S));
    kv.emplace_back("reports_per_sensor", std::to_string(REPORTS_PER_SENSOR));
    kv.emplace_back("m_range", "[1," + std::to_string(M_MAX) + "] fixed_m=" + std::to_string(FIXED_M));
    kv.emplace_back("timing_s", "T_HB=" + num(T_HB_S) + " T_CP=" + num(T_CP_S) + " T_REC=" + num(T_REC_S) +
                                    " T_COOL=" + num(T_COOL_S));
    kv.emplace_back("attestation_key_der", hex(attestationKeyDER()));
    MetricsCollector::writeRunMetadata(dir, kv);
    // Every output is complete: hash and sign them with the attestation key.
    writeResultsManifest(dir);
}

}  // namespace plosha
