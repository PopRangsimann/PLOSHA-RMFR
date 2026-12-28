#ifndef PLOSHA_CONFIG_HPP
#define PLOSHA_CONFIG_HPP

// Parameters of PLOSHA-RMFR. Values the paper fixes are cited by tex line;
// the rest are this prototype's settings, recorded in every run_metadata.txt.

#include "phases.hpp"

#include <string>
#include <vector>

namespace plosha {

// --- Cryptography (tex 3812-3815) -----------------------------------------
constexpr int PAILLIER_KEY_BITS = 2048;
constexpr int BPV_POOL_SIZE = 2048;    // C(2048,16) > 2^130 blinding subsets
constexpr int BPV_SUBSET_K = 16;
constexpr uint32_t D_MAX = 65535;      // d_rid in [0, d_max] (tex 686-696)

// --- Workload (tex 3870-3880) ---------------------------------------------
constexpr double EPOCH_S = 60.0;            // Delta
constexpr int REPORTS_PER_SENSOR = 2;       // per epoch (workload intensity)
constexpr int NUM_EPOCHS = 30;
constexpr int NUM_RUNS = 30;                // independent runs (tex 3929)
constexpr int SENSORS_PER_NODE = 100;
constexpr double HETEROGENEITY_RATIO = 5.0; // max capability ratio 5:1

// --- Partitioning (tex 3885, 3984) ----------------------------------------
constexpr int M_MAX = 16;
constexpr int M_MAX_SENSITIVITY = 20;       // Exp4 extended sweep only
// Exp6 "additional communication disruptions" (tex 4403-4405): each report's
// sensor link is down past the recovery deadline with this probability.
// With 200 reports per domain-epoch (5000 sensors x 2 / 50 domains) about
// 1 - 0.999^200 = 18% of domain-epochs lose at least one report to it, which
// is what separates A_service (tau_app < 1) from A_complete.
constexpr double EXP6_DISRUPTION_PROB = 0.001;
constexpr int FIXED_M = 8;

// --- Timing model (seconds) -------------------------------------------------
// Fog nodes are resource-constrained devices: a node of relative speed 1.0
// runs at FOG_SPEED_SCALE times the measuring host core, so a service time is
// measured_cpu / (FOG_SPEED_SCALE * speed_j). KRM and cloud run at host speed.
constexpr double FOG_SPEED_SCALE = 1.0 / 500.0;
constexpr double NET_SENSOR_FOG_S = 0.005;  // mean, spread by heterogeneity
constexpr double NET_FOG_CLOUD_S = 0.020;
constexpr double NET_KRM_S = 0.010;
constexpr double LINK_BYTES_PER_S = 12.5e6; // 100 Mbit/s fog uplink
constexpr double HEARTBEAT_INTERVAL_S = 1.0;
constexpr double T_HB_S = 3.0;              // heartbeat timeout
constexpr double TELEMETRY_INTERVAL_S = 5.0;
constexpr double TELEMETRY_FRESH_S = 2 * TELEMETRY_INTERVAL_S;
// AES-GCM messages per key before rotation is forced (tex 622-623).
constexpr uint64_t AEAD_KEY_USE_LIMIT = 1ULL << 32;
constexpr double T_CP_S = 2.0;              // checkpoint grace period
constexpr double T_REC_S = 30.0;            // recovery deadline after epoch end
constexpr double T_COOL_S = 5.0;
constexpr int B_MAX = 3;
constexpr int B_FAIL = 2;
constexpr double C_MIN = 0.2;
constexpr int QUEUE_CAPACITY = 64;          // Q_i normalizer (reports)
constexpr double L_MAX_S = 1.0;             // L_i normalizer; per-report response deadline
constexpr double SETUP_LEAD_S = 1.0;        // epoch planning/provisioning before t0
constexpr double SLOT_CLOSE_DELAY_S = 0.25; // closure waits for in-flight reports
constexpr double RECHECKPOINT_DELAY_S = 0.5;// batching of late inclusions into s+1
constexpr double ASSESS_INTERVAL_S = 5.0;   // periodic RMFR assessment
constexpr double DELEGATION_LEAD_S = 0.1;   // a delegated slot must start after this
constexpr double IW_EPSILON = 1e-9;         // epsilon of I_W (Exp2)
constexpr double C0 = 0.1;                  // capacity floor c_0 of a_i(t)
// Prior risk r_0 of b_i(t). Risk is 0 until failures or load are observed,
// which would leave a domain without a checkpoint (m* = 1). r_0 assumes that
// one node in ten may fail in an epoch: the round value in the middle of the
// 2-20% range Exp3 covers. Added after a full run; no other value was tried.
constexpr double RISK_PRIOR = 0.1;

// --- Phase II / IV / V weights --------------------------------------------
inline PhaseIIWeights phase2Weights() {
    // alpha, omega_W, omega_Q, omega_L, eta_1, eta_2
    return {0.3, 1.0 / 3, 1.0 / 3, 1.0 / 3, 0.7, 0.3};
}
inline RmfrWeights rmfrWeights() {
    // rho_1..3, alpha_c, alpha_r, alpha_k, beta_r, lambda_s, lambda_v
    return {0.5, 0.25, 0.25, 1.0 / 3, 1.0 / 3, 1.0 / 3, 0.7, 0.5, 0.5};
}
inline Thresholds initialThresholds() {
    // [tau_v, tau_r, tau_1, tau_2, tau_3, tau_f]
    return {0.8, 0.45, 0.2, 0.3, 0.6, 0.2};
}
inline AfltoParams afltoParams() {
    AfltoParams p;
    p.omega1 = 0.5; p.omega2 = 0.5;
    p.gamma = 0.8; p.alpha_h = 0.6;
    p.kappa1 = 1.0 / 3; p.kappa2 = 1.0 / 3; p.kappa3 = 1.0 / 3;
    p.s_target = 0.95; p.ru_target = 0.3; p.rel_target = 0.9;
    p.epsilon = 0.01;
    p.mu = {0.02, 0.02, 0.02, 0.02, 0.02, 0.02};
    p.lower = {0.50, 0.20, 0.10, 0.15, 0.40, 0.05};
    p.upper = {0.99, 0.80, 0.40, 0.55, 0.95, 0.50};
    p.delta_tau = 0.05;
    return p;
}

// --- Experiment configuration ---------------------------------------------
enum class SlotPolicy { Adaptive, Fixed, RiskOnly };
// Exp2 schedulers: PLOSHA and its two internal variants, plus the native
// scheduling mechanisms of the external baselines Ref. [22], [37], [38]
// running over the common backend (tex 4042-4057).
enum class Scheduler { Plosha, Reactive, NoRisk, Ref22, Ref37, Ref38 };

// Exp3/5/6 recovery schemes: RMFR (and its internal variants), plus the
// native recovery mechanisms of the external baselines (tex 4132-4149):
//   Ref24  robust PPDA: sensors send Paillier ciphertext + ECDSA signature,
//          edges verify and aggregate; no checkpoints, no sensor buffers.
//   Ref37  hybrid replication/resubmission: a domain-epoch (60 s >> 50 ms
//          task threshold) is replicated to one passive replica that holds
//          the report envelopes; on failure the replica takes over and
//          re-includes them, the rest is resubmitted by sensors.
//   Ref38  active-standby: a designated standby receives periodic state
//          syncs (every EPOCH_S / REF38_SYNC_SLOTS) and takes over on
//          failure; upstream replays reports since the last sync.
enum class Recovery { Rmfr, Ref24, Ref37, Ref38 };
constexpr int REF38_SYNC_SLOTS = 12;  // 5 s state-sync period

// Ref. [22] FedDQN hyperparameters (defaults of schemes/fed_dqn).
constexpr double DQN_GAMMA = 0.95, DQN_LR = 0.001, DQN_EPS_DECAY = 0.995, DQN_EPS_MIN = 0.01;
constexpr int DQN_BATCH = 32, DQN_REPLAY = 2000, DQN_FED_PERIOD = 5;  // federate every 5 assessments
constexpr double DQN_TARGET_UTIL = 0.8;
// Ref. [37] fluctuation-aware load: mean + kappa * std over the last
// REF37_HISTORY telemetry samples; migrate above REF37_OVERLOAD when the best
// node is lower by REF37_MARGIN.
constexpr int REF37_HISTORY = 6;
constexpr double REF37_KAPPA = 1.0, REF37_OVERLOAD = 0.8, REF37_MARGIN = 0.2;
// Ref. [38] multi-timescale EWMA (Adj) and its re-placement threshold.
constexpr double REF38_ALPHA_FAST = 0.5, REF38_ALPHA_SLOW = 0.1, REF38_ADJ_THRESHOLD = 0.8;

struct FailureEvent {          // node index crashes at fraction of an epoch
    int node;
    double epoch_fraction;
};

struct RunConfig {
    std::string variant = "full_plosha";
    int num_sensors = 1000;
    int num_fog_nodes = 10;
    int num_epochs = NUM_EPOCHS;
    int reports_per_sensor = REPORTS_PER_SENSOR;
    double heterogeneity_ratio = HETEROGENEITY_RATIO;

    SlotPolicy slot_policy = SlotPolicy::Adaptive;
    int fixed_m = FIXED_M;
    int m_max = M_MAX;
    bool dmc = true;             // durable micro-slot checkpointing
    Recovery recovery = Recovery::Rmfr;
    bool aflto = true;
    bool retransmission = true;  // sensor retransmission buffers
    Scheduler scheduler = Scheduler::Plosha;

    // Failures: number of nodes crashed per epoch at a fixed fraction, or an
    // explicit list applied in every epoch.
    int failures_per_epoch = 0;
    double failure_fraction = 0.5;
    // Probability that a report's link is disrupted until after the
    // recovery deadline (Exp6); drawn per report from the matched trace.
    double disruption_fraction = 0.0;
    // Per-epoch report-rate multiplier and node speed multiplier schedules.
    int burst_from_epoch = -1;
    double burst_multiplier = 1.0;
    int degrade_from_epoch = -1;
    double degrade_node_fraction = 0.0;
    double degrade_speed_multiplier = 1.0;
    // Uniform speed multiplier for every node (Exp4 reduced capacity).
    double speed_multiplier = 1.0;
    // Initial reliability of every node (Exp4 elevated risk).
    double initial_reliability = 1.0;

    // Decrypt every finalized aggregate and compare with ground truth.
    bool verify_decrypt = true;
    std::string dataset_path = "../../../dataset/plosha_dataset.csv";
};

// Command-line options.
struct CliOptions {
    int experiment = 0;          // 1-6, 0 = all
    std::string variant;         // optional filter (Exp1/3/5/6 variants)
    int runs = NUM_RUNS;
    int epochs = NUM_EPOCHS;
    int threads = 0;             // 0 = hardware concurrency
    bool smoke = false;          // tiny configuration for tests
    std::string output_dir = "..";
    std::string calibration_path;  // --calibration FILE (empty: measure at startup)
    std::string dataset_path = "../../../dataset/plosha_dataset.csv";
};

} // namespace plosha

#endif // PLOSHA_CONFIG_HPP
