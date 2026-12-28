// Discrete-event simulation of PLOSHA-RMFR (References/PLOSHA-RMFR.tex).
//
// Phase I   attestation, per-domain versioned AES-256-GCM keys, sensor HMAC keys
// Phase II  signed heartbeats/telemetry, EWMA prediction, Cap/FE/Risk/Status
// Phase III closed-form m*, epoch manifest, report admission and Paillier
//           transformation, micro-slot aggregation, DMC checkpoint registration
// Phase IV  V_op, Phi, RU, B, Mode, activation guards, candidate selection,
//           delegation, selective micro-slot recovery, generation-fenced failover,
//           reliability reinforcement
// Phase V   AFLTO threshold update with projection onto T
//
// All cryptography is executed for real. The calibrated cost of the primitives
// an operation executed (CostModel over the per-thread operation counters),
// divided by the executing server's rate, is its service time on the
// simulated clock (fog nodes: FOG_SPEED_SCALE * speed; KRM and cloud: 1).

#include "engine.hpp"
#include "dqn_network.hpp"

#include <algorithm>
#include <thread>
#include <cmath>
#include <cstring>
#include <ctime>
#include <unistd.h>
#include <deque>
#include <fstream>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>

namespace plosha {

// ---------------------------------------------------------------------------
// Dataset
// ---------------------------------------------------------------------------
Dataset::Dataset(const std::string& csv_path) {
    std::ifstream f(csv_path);
    if (!f) throw std::runtime_error("cannot open dataset " + csv_path);
    std::string line;
    if (!std::getline(f, line)) throw std::runtime_error("empty dataset " + csv_path);
    int col = -1;
    {
        std::stringstream ss(line);
        std::string h;
        for (int c = 0; std::getline(ss, h, ','); ++c)
            if (h == "Temperature") col = c;
    }
    if (col < 0) throw std::runtime_error("dataset has no Temperature column");
    while (std::getline(f, line)) {
        if (line.empty()) continue;
        std::stringstream ss(line);
        std::string cell;
        for (int c = 0; c <= col; ++c)
            if (!std::getline(ss, cell, ',')) throw std::runtime_error("short dataset row");
        const double v = std::stod(cell);
        const long long q = std::llround(v * 100.0);  // 0.01 resolution
        if (q < 0 || q > static_cast<long long>(D_MAX))
            throw std::runtime_error("dataset value outside [0, d_max]: " + cell);
        values_.push_back(static_cast<uint32_t>(q));
    }
    if (values_.empty()) throw std::runtime_error("dataset has no rows");
}

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

// Deterministic per-key uniform numbers so traces are matched across variants.
uint64_t mix(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}
double u01(uint64_t seed, uint64_t a, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0) {
    uint64_t h = mix(seed ^ mix(a ^ mix(b ^ mix(c ^ mix(d)))));
    return static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0);
}
enum Stream : uint64_t { kSpeed = 1, kNet, kPhase, kData, kDisrupt, kFail, kDegrade, kHb };

// Cost model of the run executing on this thread (set by ModelScope).
thread_local const CostModel* t_model = nullptr;
struct ModelScope {
    const CostModel* prev;
    explicit ModelScope(const CostModel* m) : prev(t_model) { t_model = m; }
    ~ModelScope() { t_model = prev; }
};
// Modeled CPU ms of the primitives executed since construction.
struct CpuTimer {
    OpCounts o0 = threadOps();
    double ms() const {
        if (!t_model) throw std::logic_error("CpuTimer used outside a ModelScope");
        return t_model->ms(threadOps() - o0);
    }
    OpCounts ops() const { return threadOps() - o0; }
};
// Modelled CPU time of an operation count (same model as CpuTimer).
double modelMs(const OpCounts& d) {
    if (!t_model) throw std::logic_error("modelMs used outside a ModelScope");
    return t_model->ms(d);
}
// Measured thread CPU (reported overhead metrics only; never drives the clock).
struct MeasuredTimer {
    double t0 = threadCpuMs();
    double ms() const { return threadCpuMs() - t0; }
};

struct Done {
    double cpu_ms = 0.0;
    std::function<void()> fn;
};
using Work = std::function<Done()>;

struct Server {
    std::deque<std::pair<double, Work>> q;
    std::deque<std::pair<double, Work>> prio;  // checkpoint jobs, served before q
    bool busy = false;
    int64_t q_enqueued = 0, q_started = 0;     // jobs that entered / left q
    size_t waiting() const { return q.size() + prio.size(); }
};

struct Event {
    double t;
    uint64_t seq;
    std::function<void()> fn;
};
struct EventLater {
    bool operator()(const Event& a, const Event& b) const {
        return a.t > b.t || (a.t == b.t && a.seq > b.seq);
    }
};

struct Envelope {
    Bytes aad;
    std::array<uint8_t, kNonceBytes> nonce{};
    Bytes ct;
    std::array<uint8_t, kHmacBytes> tag{};
    Bytes psig;  // Ref. [24] native report: ECDSA signature over a_rid || Paillier ciphertext
    size_t size() const {
        return psig.empty() ? aad.size() + nonce.size() + ct.size() + tag.size() : aad.size() + ct.size() + psig.size();
    }
};

struct CpMsg {         // signed DMC checkpoint message (one or more CP_{i,e,k})
    int writer = -1;
    std::shared_ptr<SigningKey> key;
    Bytes msg, sig;
    struct Item {
        int k = 0;
        uint32_t gen = 0, kv = 0, s = 0;
        BnPtr C;
        std::vector<uint32_t> cover;
        std::array<uint8_t, 32> h{};
        size_t blob_bytes = 0;
    };
    std::vector<Item> items;
    double t_sent = 0, fog_ms = 0;
};

struct Report {
    uint32_t sensor;  // index within the domain
    uint32_t q;       // sequence within the epoch
    uint32_t k;       // micro-slot
    uint32_t qk;      // sequence within the micro-slot (rid component q)
    double t_gen;
    uint32_t d;
    bool disrupted;
};

struct SlotReg {      // KRM registry entry Ref(CP_{i,e,k})
    uint32_t version = 0;
    std::shared_ptr<const CpMsg> src;  // stored signed checkpoint message
    BnPtr C;
    std::vector<uint32_t> cover;
    size_t blob_bytes = 0;
};

struct FailRec {      // one injected outage affecting this domain-epoch
    int node = -1;
    double t_fail = 0, t_detect = -1, t_fence = -1, t_owner = -1, t_key = -1,
           t_restore = -1, t_target = -1;
    std::vector<uint32_t> target;  // E_due(t_fail)
    int64_t n_due = 0, n_cp = 0;
    bool fenced = false;
    bool owner = false;             // the failed node owned the domain-epoch
    bool assessed = false;          // a Phase IV decision ran after detection
    bool blocked_no_cand = false;   // failover chosen, no eligible candidate
    bool blocked_guard = false;     // failover chosen, AllowEmergency refused
};

struct DE {           // domain-epoch (i, e)
    int i = 0, e = 0;
    double t0 = 0, t_end = 0, deadline = 0;
    int m = 1;
    uint32_t gen = 0, kv = 0;
    int owner = -1;
    std::array<uint8_t, 32> h{};
    std::vector<Report> rep;
    std::vector<std::vector<uint32_t>> E;   // E_{i,e,k}
    std::vector<int> writer;                // authorized slot writer (KRM)
    std::vector<uint64_t> writer_inc;       // attested incarnation the slot was assigned to
    uint64_t owner_inc = 0;                 // attested incarnation the domain-epoch was assigned to
    int rc_target = -1;                     // node the active recovery operation depends on
    std::vector<int> route;                 // sensors' routing per slot
    std::vector<char> writer_changed;       // slot writer reassigned this epoch
    std::vector<SlotReg> reg;
    std::vector<char> reg_flag;
    int64_t n_reg = 0;
    // sensor-side buffers
    std::vector<Envelope> env;
    std::vector<char> generated, acked;
    std::vector<int> lost_at;    // node a report was last lost at (crashed writer), -1 if none
    std::vector<double> lost_t;  // time of that loss
    std::vector<char> resent;    // retransmitted after being lost
    // timing per report
    std::vector<double> t_admit, t_regd;
    RecoveryControl rc;
    int activations = 0;
    int priority = -1;  // Ref. [22] K-means task priority (0 low .. 2 high)
    int backup = -1;    // Ref. [37] passive replica / Ref. [38] standby
    std::vector<char> rep_held;  // Ref. [37]: envelope held by the replica
    double last_ru = 0.0;
    bool have_ru = false;
    bool finalized = false, finalize_queued = false;
    double t_freeze = -1;                       // time I_rec was frozen for finalization
    RecoveryMode mode = RecoveryMode::Normal;   // last executed recovery mode
    OpCounts train_ops_pending;                 // Ref22 training operations inside the current decision
    double plan_cap = 0, plan_risk = 0, plan_a = 0, plan_b = 0, plan_beta_rec = 0, plan_cpu_ms = 0;
    double c_cp = 0.0;            // measured checkpoint cost (ms)
    double rec_cost_sum = 0.0;    // sum over admissions of measured per-report cost (ms)
    int64_t rec_cost_n = 0;
    std::vector<FailRec> fails;
    std::set<int> scope_nodes;
    double slotStart(int k) const { return t0 + k * (t_end - t0) / m; }
    double slotEnd(int k) const { return t0 + (k + 1) * (t_end - t0) / m; }
};

struct LocalSlot {
    BnPtr C;
    std::vector<uint32_t> cover;
    uint32_t sent_version = 0;
    bool closed = false, dirty = false, flush_pending = false;
};
struct LocalDE {
    uint32_t gen = 0;
    std::vector<char> included;
    std::map<int, LocalSlot> slots;
};

struct Node {
    int id = 0;
    double base_speed = 1.0, speed = 1.0, net_s = NET_SENSOR_FOG_S;
    bool alive = true;
    uint64_t incarnation = 0;
    std::shared_ptr<SigningKey> key;
    Bytes cert;
    Bytes channel_key;
    Server srv;
    std::map<std::pair<int, int>, LocalDE> local;
    std::map<std::pair<int, uint32_t>, Bytes> keys;  // (domain, version)
    std::set<int> auth;                              // sensor auth keys held
    double uplink_free = 0.0;
    uint64_t seq = 0;
    double win_busy = 0, win_lat = 0;
    int64_t win_lat_n = 0;
    double win_start = 0;
    std::vector<int64_t> ep_admitted, ep_assigned, ep_registered;
    std::vector<double> ep_service;
    std::vector<char> ep_outage, ep_alive_end;
};

struct View {         // KRM's view of a node
    NodeState cur, hat;
    double t_state = 0;
    uint64_t q_last = 0;  // q_i^last of the last accepted status report
    bool available = true, attested = true;
    bool reserved = false;     // processing resources reserved in the current epoch ...
    int reserved_for = -1;     // ... for this domain (-1: none)
    uint64_t inc = 0;     // attestations of this node: a restarted enclave is a new incarnation
    double last_hb = 0;
    double rel = 1.0;
    const SigningKey* key = nullptr;
};

struct Domain {
    int home = 0, owner = 0;
    bool left_by_outage = false;  // its registered node lost it through an outage
    uint32_t gen_counter = 0, kv = 0;
    std::map<uint32_t, Bytes> keys;
    std::vector<Bytes> auth_keys;
    std::vector<uint64_t> counter;
    std::map<uint32_t, uint64_t> key_uses;  // AEAD encryptions per key version
    std::vector<uint64_t> sensor_gid;
    AfltoState aflto;
    bool rotate = false;
};

struct EpochAcc {
    std::map<std::string, double> total;
    std::map<std::string, std::pair<double, int64_t>> mean;
    void add(const std::string& k, double v) { total[k] += v; }
    void sample(const std::string& k, double v) {
        auto& p = mean[k];
        p.first += v;
        p.second += 1;
    }
};

constexpr int KRM = -1;
constexpr int CLOUD = -2;

}  // namespace

// ---------------------------------------------------------------------------
struct Simulation::Impl {
    const RunConfig cfg;
    const SharedContext& ctx;
    const uint64_t seed;
    RunAudit& audit;
    PaillierOps ops;
    SigningKey krm_key, cloud_key;
    std::set<std::pair<uint32_t, uint32_t>> cloud_commits;  // (i, e) committed at the cloud
    const PhaseIIWeights w2 = phase2Weights();
    const RmfrWeights wr = rmfrWeights();
    const AfltoParams ap = afltoParams();

    std::priority_queue<Event, std::vector<Event>, EventLater> events;
    uint64_t seq = 0;
    double now = 0.0;

    std::deque<Node> nodes;
    std::vector<View> views;
    std::vector<Domain> domains;
    std::vector<std::vector<std::unique_ptr<DE>>> des;  // [e][i]
    Server krm, cloud;
    std::vector<EpochAcc> acc;
    std::vector<int> finalized_count;
    std::vector<double> report_cpu_samples;

    // ---- External baseline schedulers (Exp2, tex 4042-4057) ---------------
    // Ref. [22] FedDQN: per-node DQN agent, K-means task priority, federated
    // averaging. Ref. [37]: fluctuation-aware expected-load placement on
    // current measurements. Ref. [38]: multi-timescale EWMA rate prediction
    // with proactive re-placement (Heu/Adj). Each replaces only the
    // delegation decision; report processing and checkpointing are common.
    struct DqnSample { std::vector<double> s; int a; double r; std::vector<double> s2; };
    struct DqnAgent { DQNNetwork net; std::deque<DqnSample> replay; int64_t decisions = 0; };
    struct DqnPending { std::vector<double> s; int a; int node; };
    std::vector<DqnAgent> dqn;
    std::map<std::pair<int, int>, DqnPending> dqn_pending;  // (domain, epoch)
    std::mt19937_64 brng;
    double dqn_eps = 1.0;
    int64_t assess_rounds = 0;
    std::vector<std::deque<double>> w_hist;                 // Ref. [37]
    std::vector<double> ew_fast, ew_slow;                   // Ref. [38]
    static constexpr int kDqnActions = 4;                   // keep + 3 least-loaded targets
    static constexpr int kDqnState = 5;
    double end_time = 0.0;
    int sensors_per_domain = 0;
    std::vector<InstanceRecord> instances;
    std::map<int, double> owner_rec_cost;  // smoothed per-report reconstruction cost (ms) measured per owner
    double run_rec_sum = 0.0;
    int64_t run_rec_n = 0;

    Impl(const RunConfig& c, const SharedContext& x, uint64_t s, RunAudit& a)
        : cfg(c), ctx(x), seed(s), audit(a), ops(x.paillier.pub()) {}

    // ---- infrastructure -------------------------------------------------
    void at(double t, std::function<void()> fn) {
        events.push(Event{t, seq++, std::move(fn)});
    }
    double epochLen() const { return EPOCH_S; }
    double epochStart(int e) const { return SETUP_LEAD_S + e * EPOCH_S; }
    int epochAt(double t) const {
        int e = static_cast<int>(std::floor((t - SETUP_LEAD_S) / EPOCH_S));
        return std::min(std::max(e, 0), cfg.num_epochs - 1);
    }
    EpochAcc& A(int e) { return acc[static_cast<size_t>(e)]; }
    Server& server(int who) { return who == KRM ? krm : who == CLOUD ? cloud : nodes[who].srv; }

    void cpu(int who, int e, double ms) {
        if (who >= 0) A(e).add("fog_cpu_ms", ms);
        else if (who == KRM) A(e).add("krm_cpu_ms", ms);
        else A(e).add("cloud_cpu_ms", ms);
    }

    // Enqueue work on a FIFO server. Work runs (real crypto) when service
    // starts; its completion callback fires after the scaled service time.
    // Priority work (checkpoints) is served before the FIFO queue, in its own
    // arrival order; the job in service is never interrupted.
    void enqueue(int who, int e, Work w, bool priority = false) {
        if (who >= 0 && !nodes[who].alive) return;
        Server& s = server(who);
        (priority ? s.prio : s.q).emplace_back(now, [this, who, e, w = std::move(w)]() {
            Done d = w();
            cpu(who, e, d.cpu_ms);
            return d;
        });
        if (!priority) s.q_enqueued++;
        if (!s.busy) startNext(who);
    }
    void startNext(int who) {
        Server& s = server(who);
        if (s.busy || s.waiting() == 0) return;
        if (who >= 0 && !nodes[who].alive) {
            s.q.clear();
            s.prio.clear();
            return;
        }
        const bool priority = !s.prio.empty();
        auto& queue = priority ? s.prio : s.q;
        auto job = std::move(queue.front());
        queue.pop_front();
        if (!priority) s.q_started++;
        s.busy = true;
        Done d = job.second();
        const double rate = who >= 0 ? FOG_SPEED_SCALE * nodes[who].speed : 1.0;
        const double svc = d.cpu_ms / 1000.0 / rate;
        uint64_t inc = 0;
        if (who >= 0) {
            nodes[who].win_busy += svc;
            inc = nodes[who].incarnation;
        }
        at(now + svc, [this, who, inc, fn = std::move(d.fn)]() {
            if (who >= 0 && nodes[who].incarnation != inc) return;
            server(who).busy = false;
            if (fn) fn();
            startNext(who);
        });
    }
    size_t queueLen(int who) { Server& s = server(who); return s.waiting() + (s.busy ? 1 : 0); }

    // Serialized fog uplink (bandwidth contention) to the cloud.
    double uplinkArrival(int node, size_t bytes) {
        Node& n = nodes[node];
        const double start = std::max(now, n.uplink_free);
        n.uplink_free = start + bytes / LINK_BYTES_PER_S;
        return n.uplink_free + NET_FOG_CLOUD_S;
    }
    // Delegation traffic B_del (tex 3744-3750) is part of recovery traffic.
    static constexpr const char* kDelegationParent = "b_rec";
    // b_rec_other is the recovery traffic outside B_del, kept so tests can
    // check b_rec = b_rec_other + b_del exactly.
    void bytes(int e, const char* cat, size_t b) {
        if (std::strcmp(cat, "b_del") == 0) A(e).add(kDelegationParent, static_cast<double>(b));
        if (std::strcmp(cat, "b_rec") == 0) A(e).add("b_rec_other", static_cast<double>(b));
        A(e).add(cat, static_cast<double>(b));
    }

    // ---- setup ----------------------------------------------------------
    void attestNode(int j) {
        Node& n = nodes[j];
        n.key = std::make_shared<SigningKey>();
        CpuTimer t;
        n.cert = attestationKey().sign(n.key->publicKeyDER());
        n.channel_key = randomBytes(32);
        const double node_ms = t.ms();
        CpuTimer tk;
        if (!verifySignature(attestationKey().pkey(), n.key->publicKeyDER(), n.cert))
            throw std::runtime_error("attestation certificate rejected");
        const double krm_ms = tk.ms();
        const int e = epochAt(now);
        cpu(j, e, node_ms);
        cpu(KRM, e, krm_ms);
        bytes(e, "b_coord", n.key->publicKeyDER().size() + n.cert.size());
        View& v = views[j];
        v.key = n.key.get();
        v.available = true;
        v.attested = true;
        v.inc++;
        v.last_hb = now;
        v.t_state = now;
        v.cur = NodeState{0, 0, 0, v.rel};
        v.hat = v.cur;
    }

    void setup() {
        const int n = cfg.num_fog_nodes;
        if (n <= 0 || cfg.num_sensors % n != 0)
            throw std::invalid_argument("num_sensors must be a positive multiple of num_fog_nodes");
        sensors_per_domain = cfg.num_sensors / n;
        nodes.resize(n);
        views.resize(n);
        domains.resize(n);
        acc.resize(cfg.num_epochs);
        finalized_count.assign(cfg.num_epochs, 0);
        des.resize(cfg.num_epochs);
        w_hist.assign(n, {});
        ew_fast.assign(n, 0.0);
        ew_slow.assign(n, 0.0);
        if (cfg.scheduler == Scheduler::Ref22) {
            brng.seed(seed ^ 0x22feddeadbeefULL);
            std::mt19937 init(static_cast<uint32_t>(seed ^ 0x2222));
            dqn.resize(n);
            DQNNetwork g;
            g.init(kDqnState, kDqnActions, init);
            for (auto& a : dqn) a.net = g;  // common initial global model
        }
        // Capability ratio r:1 with mean speed 1: speeds uniform in [s, r s].
        const double r = cfg.heterogeneity_ratio;
        const double s_min = 2.0 / (1.0 + r);
        for (int j = 0; j < n; ++j) {
            Node& nd = nodes[j];
            nd.id = j;
            nd.base_speed = s_min + (r * s_min - s_min) * u01(seed, kSpeed, j);
            nd.speed = nd.base_speed * cfg.speed_multiplier;
            nd.net_s = NET_SENSOR_FOG_S * (0.5 + u01(seed, kNet, j));
            nd.ep_admitted.assign(cfg.num_epochs, 0);
            nd.ep_assigned.assign(cfg.num_epochs, 0);
            nd.ep_registered.assign(cfg.num_epochs, 0);
            nd.ep_service.assign(cfg.num_epochs, 0.0);
            nd.ep_outage.assign(cfg.num_epochs, 0);
            nd.ep_alive_end.assign(cfg.num_epochs, 0);
            views[j].rel = cfg.initial_reliability;
            attestNode(j);
        }
        for (int i = 0; i < n; ++i) {
            Domain& d = domains[i];
            d.home = d.owner = i;
            d.aflto.tau = initialThresholds();
            d.keys[0] = randomBytes(32);
            for (int s = 0; s < sensors_per_domain; ++s) {
                d.auth_keys.push_back(randomBytes(32));
                d.counter.push_back(0);
                d.sensor_gid.push_back(static_cast<uint64_t>(i) * sensors_per_domain + s);
            }
            provision(i, i, {0}, 0, "b_coord");
        }
        // Periodic processes.
        for (int j = 0; j < n; ++j) {
            const double ph = u01(seed, kHb, j);
            at(ph * HEARTBEAT_INTERVAL_S, [this, j]() { heartbeat(j); });
            at(ph * TELEMETRY_INTERVAL_S, [this, j]() { telemetry(j); });
        }
        at(ASSESS_INTERVAL_S, [this]() { periodicAssessment(); });
        end_time = epochStart(cfg.num_epochs) + T_REC_S + 5.0;
        for (int e = 0; e < cfg.num_epochs; ++e) {
            at(epochStart(e) - SETUP_LEAD_S, [this, e]() { epochSetup(e); });
            at(epochStart(e) + EPOCH_S, [this, e]() { epochEnd(e); });
        }
    }

    // KRM provisions domain keys of the given versions plus sensor auth keys
    // to a node over its attestation-bound channel (real AES-GCM).
    void provision(int domain, int node, std::vector<uint32_t> versions, int e,
                   const char* cat, std::function<void()> then = nullptr) {
        Domain& d = domains[domain];
        Bytes pkg;
        for (uint32_t v : versions) {
            putU32(pkg, v);
            putBytes(pkg, d.keys.at(v));
        }
        for (auto& k : d.auth_keys) putBytes(pkg, k);
        const uint64_t inc = nodes[node].incarnation;
        enqueue(KRM, e, [this, node, pkg, e, cat, versions, domain, inc, then]() mutable {
            CpuTimer t;
            Bytes aad;
            putU32(aad, static_cast<uint32_t>(domain));
            putU32(aad, static_cast<uint32_t>(node));
            const uint64_t ctr = ++nodes[node].seq;
            auto nonce = makeNonce(0xC0DE0000u + static_cast<uint32_t>(node), ctr);
            Bytes ct = aeadEncrypt(nodes[node].channel_key, nonce, aad, pkg);
            const double ms = t.ms();
            return Done{ms, [this, node, ct, aad, nonce, e, cat, versions, domain, inc, then]() {
                bytes(e, cat, ct.size() + aad.size() + kNonceBytes);
                at(now + NET_KRM_S + ct.size() / LINK_BYTES_PER_S,
                   [this, node, ct, aad, nonce, e, versions, domain, inc, then]() {
                       if (!nodes[node].alive || nodes[node].incarnation != inc) return;
                       enqueue(node, e, [this, node, ct, aad, nonce, versions, domain, then]() {
                           CpuTimer t2;
                           Bytes pt;
                           if (!aeadDecrypt(nodes[node].channel_key, nonce, aad, ct, pt))
                               throw std::runtime_error("key package authentication failed");
                           const double ms2 = t2.ms();
                           for (uint32_t v : versions)
                               nodes[node].keys[{domain, v}] = domains[domain].keys.at(v);
                           nodes[node].auth.insert(domain);
                           return Done{ms2, then};
                       });
                   });
            }};
        });
    }

    // ---- Phase II: heartbeats, telemetry, prediction ----------------------
    void heartbeat(int j) {
        if (now > end_time) return;
        at(now + HEARTBEAT_INTERVAL_S, [this, j]() { heartbeat(j); });
        Node& n = nodes[j];
        if (!n.alive) return;
        // Control path of the enclave: signed outside the report queue.
        CpuTimer t;
        Bytes msg;
        putU32(msg, static_cast<uint32_t>(j));
        putU64(msg, ++n.seq);
        putU64(msg, static_cast<uint64_t>(now * 1e6));
        Bytes sig = n.key->sign(msg);
        const int e = epochAt(now);
        cpu(j, e, t.ms());
        bytes(e, "b_coord", msg.size() + sig.size());
        std::shared_ptr<SigningKey> key = n.key;
        const uint64_t inc = n.incarnation;
        at(now + NET_KRM_S, [this, j, msg, sig, key, e, inc]() {
            enqueue(KRM, e, [this, j, msg, sig, key, inc]() {
                CpuTimer t2;
                const bool ok = verifySignature(key->pkey(), msg, sig);
                const double ms = t2.ms();
                return Done{ms, [this, j, ok, inc]() {
                    if (!ok) throw std::runtime_error("heartbeat signature rejected");
                    if (nodes[j].incarnation != inc || !views[j].attested) return;
                    views[j].last_hb = now;
                    const double expect = now;
                    at(now + T_HB_S, [this, j, expect]() { heartbeatTimeout(j, expect); });
                }};
            });
        });
    }

    // Authority over a domain-epoch or slot is bound to the attested enclave
    // incarnation it was assigned to. A node that restarts re-attests as a
    // fresh enclave without the state it held (keys, local aggregates), so
    // the KRM treats its earlier assignments as unavailable, exactly like
    // before the restart, until they are failed over or reassigned.
    bool ownerLive(const DE& de) const {
        return views[de.owner].available && views[de.owner].inc == de.owner_inc;
    }
    bool writerLive(const DE& de, int k) const {
        const int w = de.writer[k];
        return views[w].available && views[w].inc == de.writer_inc[k];
    }

    // Node j restarted and re-attested. Domain-epochs still open from before
    // (in their recovery window) that it owned or wrote slots for lost that
    // state: the KRM reassigns its slots to a live owner, or reassesses a
    // domain-epoch it owned so that failover can take over.
    void revokeRestarted(int j) {
        for (auto& row : des)
            for (auto& dep : row) {
                if (!dep || dep->finalized) continue;
                DE& de = *dep;
                std::vector<int> lost;
                for (int k = 0; k < de.m; ++k)
                    if (de.writer[k] == j && !writerLive(de, k)) lost.push_back(k);
                const bool owner_lost = de.owner == j && !ownerLive(de);
                if (lost.empty() && !owner_lost) continue;
                if (owner_lost) {
                    audit.restart_revoked_owner++;
                    assess(de, true);
                } else {
                    audit.restart_revoked_slots += static_cast<int64_t>(lost.size());
                    reassignOrphans(de, lost);
                }
            }
    }

    void heartbeatTimeout(int j, double expect) {
        View& v = views[j];
        if (v.last_hb != expect || !v.available) return;
        v.available = false;
        v.attested = false;
        // Detection: every open domain-epoch whose owner or slot writer is j.
        for (int e = 0; e < cfg.num_epochs; ++e)
            for (auto& dep : des[e]) {
                if (!dep || dep->finalized) continue;
                DE& de = *dep;
                for (auto& f : de.fails)
                    if (f.node == j && f.t_detect < 0) f.t_detect = now;
                // The active recovery operation depended on j (the failover
                // or delegation target) and can no longer complete: it is
                // terminated (Active cleared, tex 1678-1679) so that later
                // recovery of this domain-epoch is not blocked for good.
                if (de.rc.active && de.rc_target == j) {
                    de.rc.active = false;
                    de.rc_target = -1;
                    audit.recovery_terminated++;
                }
                if (de.owner == j) {
                    assess(de, true);
                } else {
                    std::vector<int> orphan;
                    for (int k = 0; k < de.m; ++k)
                        if (de.writer[k] == j) orphan.push_back(k);
                    if (!orphan.empty()) reassignOrphans(de, orphan);
                }
            }
    }

    void telemetry(int j) {
        if (now > end_time) return;
        at(now + TELEMETRY_INTERVAL_S, [this, j]() { telemetry(j); });
        Node& n = nodes[j];
        if (!n.alive) return;
        const double win = std::max(1e-9, now - n.win_start);
        NodeState st;
        st.W = std::min(1.0, n.win_busy / win);
        st.Q = std::min(1.0, static_cast<double>(queueLen(j)) / QUEUE_CAPACITY);
        st.L = n.win_lat_n > 0 ? std::min(1.0, (n.win_lat / n.win_lat_n) / L_MAX_S) : 0.0;
        n.win_busy = n.win_lat = 0;
        n.win_lat_n = 0;
        n.win_start = now;
        const int e = epochAt(now);
        A(e).sample("queue_occupancy", st.Q);
        // SR_i(t) = (i, e, q_i, t, W_i, Q_i), signed over STAT || SR (tex 831-845).
        CpuTimer t;
        StatusReport sr;
        sr.i = static_cast<uint32_t>(j);
        sr.e = static_cast<uint32_t>(e);
        sr.q = ++n.seq;
        sr.t = now;
        sr.W = st.W;
        sr.Q = st.Q;
        // The KRM's own latency monitor (tex 873-875), outside the signed SR.
        const double L_obs = st.L;
        const Bytes msg = statusMessage(sr);
        Bytes sig = n.key->sign(msg);
        cpu(j, e, t.ms());
        bytes(e, "b_coord", msg.size() + sig.size());
        std::shared_ptr<SigningKey> key = n.key;
        const uint64_t inc = n.incarnation;
        at(now + NET_KRM_S, [this, j, msg, sig, key, sr, e, inc, L_obs]() {
            enqueue(KRM, e, [this, j, msg, sig, key, sr, inc, L_obs]() {
                CpuTimer t2;
                const bool ok = verifySignature(key->pkey(), msg, sig) && msg == statusMessage(sr);
                const double ms = t2.ms();
                return Done{ms, [this, j, ok, sr, inc, L_obs]() {
                    if (!ok) throw std::runtime_error("telemetry signature rejected");
                    if (nodes[j].incarnation != inc || !views[j].attested) return;  // Attest(F_i)
                    acceptStatus(j, sr, L_obs);
                }};
            });
        });
    }

    // Valid_stat (tex 848-866): current epoch, q_i > q_i^last, Fresh,
    // RangeValid; on acceptance q_i^last <- q_i. Rejected reports are discarded
    // and counted per reason.
    bool acceptStatus(int j, const StatusReport& sr, double L_obs) {
        View& v = views[j];
        switch (validStatus(sr, static_cast<uint32_t>(epochAt(now)), v.q_last, now, TELEMETRY_FRESH_S)) {
        case StatusCheck::WrongEpoch: audit.status_rejected_epoch++; return false;
        case StatusCheck::Replayed: audit.status_rejected_replay++; return false;
        case StatusCheck::Stale: audit.status_rejected_stale++; return false;
        case StatusCheck::OutOfRange: audit.status_rejected_range++; return false;
        case StatusCheck::Ok: break;
        }
        v.q_last = sr.q;
        audit.status_accepted++;
        v.cur.W = sr.W;
        v.cur.Q = sr.Q;
        v.cur.L = L_obs;
        v.cur.Rel = v.rel;
        v.hat = ewma(v.cur, v.hat, w2.alpha);
        baselineObserve(j, v.cur);
        v.t_state = now;
        return true;
    }

    bool fresh(int j) const { return now - views[j].t_state <= TELEMETRY_FRESH_S; }

    static constexpr uint64_t kPredictFlops = 12;  // multiply-adds in predict()
    Prediction pred(int j) const {
        const View& v = views[j];
        NodeState h = cfg.scheduler == Scheduler::Reactive ? v.cur : v.hat;
        h.Rel = v.rel;
        countFlops(kPredictFlops);  // Cap, FE, Risk (Phase II Steps 3-5)
        if (cfg.scheduler == Scheduler::NoRisk) return predictNoRisk(h, v.available, fresh(j), w2);
        return predict(h, v.available, fresh(j), w2);
    }

    // ---- Phase III: epoch planning and manifest ---------------------------
    void epochSetup(int e) {
        const double t0 = epochStart(e);
        // Crashed nodes restart with a fresh enclave and re-attest.
        for (auto& nd : nodes)
            if (!nd.alive) {
                nd.alive = true;
                nd.incarnation++;
                nd.srv = Server{};
                nd.local.clear();
                nd.keys.clear();
                nd.auth.clear();
                nd.uplink_free = now;
                nd.win_busy = nd.win_lat = 0;
                nd.win_lat_n = 0;
                nd.win_start = now;
                attestNode(nd.id);
                revokeRestarted(nd.id);
            }
        for (auto& v : views) {
            v.reserved = false;
            v.reserved_for = -1;
        }
        if (cfg.degrade_from_epoch >= 0 && e == cfg.degrade_from_epoch) {
            std::vector<int> idx(nodes.size());
            for (size_t j = 0; j < idx.size(); ++j) idx[j] = static_cast<int>(j);
            std::sort(idx.begin(), idx.end(), [this](int a, int b) {
                return u01(seed, kDegrade, a) < u01(seed, kDegrade, b);
            });
            const int cnt = static_cast<int>(std::llround(cfg.degrade_node_fraction * nodes.size()));
            for (int c = 0; c < cnt; ++c) nodes[idx[c]].speed *= cfg.degrade_speed_multiplier;
        }
        backups_held.assign(nodes.size(), 0);
        taken_over.assign(nodes.size(), {});
        const int R = reportsPerSensor(e);
        des[e].resize(domains.size());
        std::vector<int64_t> owned(nodes.size(), 0);
        for (size_t i = 0; i < domains.size(); ++i) {
            Domain& d = domains[i];
            // Within an epoch, ownership changes only through failover (tex
            // 1891-1901). At the epoch boundary a domain that left its
            // registered node because of an outage returns once that node
            // is available and attested again: new generation, fresh key.
            // Otherwise domains accumulate on the nodes that survived
            // earlier outages. A domain that left an overloaded node stays.
            if (d.owner != d.home && d.left_by_outage && views[d.home].available && views[d.home].attested) {
                d.owner = d.home;
                d.gen_counter++;
                d.rotate = true;
                audit.failbacks++;
            } else if (d.owner != d.home && views[d.home].available) {
                audit.moves_kept++;
            }
            audit.max_domains_owned_at_start =
                std::max<int64_t>(audit.max_domains_owned_at_start, ++owned[d.owner]);
            if (d.rotate) {
                d.kv++;
                d.keys[d.kv] = randomBytes(32);
                d.rotate = false;
            }
            if (!nodes[d.owner].keys.count({static_cast<int>(i), d.kv}) || !nodes[d.owner].auth.count(static_cast<int>(i)))
                provision(static_cast<int>(i), d.owner, {d.kv}, e, "b_coord");
            planEpoch(static_cast<int>(i), e, t0, R);
        }
        // Failure injection for this epoch.
        if (cfg.failures_per_epoch > 0) {
            if (cfg.failures_per_epoch > static_cast<int>(nodes.size()))
                throw std::invalid_argument("more failures than nodes");
            std::vector<int> idx(nodes.size());
            for (size_t j = 0; j < idx.size(); ++j) idx[j] = static_cast<int>(j);
            std::sort(idx.begin(), idx.end(), [this, e](int a, int b) {
                return u01(seed, kFail, e, a) < u01(seed, kFail, e, b);
            });
            const double tf = t0 + cfg.failure_fraction * EPOCH_S;
            for (int c = 0; c < cfg.failures_per_epoch; ++c) {
                const int j = idx[c];
                at(tf, [this, j]() { crash(j); });
            }
        }
    }

    int reportsPerSensor(int e) const {
        double r = cfg.reports_per_sensor;
        if (cfg.burst_from_epoch >= 0 && e >= cfg.burst_from_epoch) r *= cfg.burst_multiplier;
        const long long ri = std::llround(r);
        if (std::fabs(r - static_cast<double>(ri)) > 1e-9 || ri < 1)
            throw std::invalid_argument("reports per sensor per epoch must be a positive integer");
        return static_cast<int>(ri);
    }

    void planEpoch(int i, int e, double t0, int R) {
        Domain& d = domains[i];
        auto dep = std::make_unique<DE>();
        DE& de = *dep;
        de.i = i;
        de.e = e;
        de.t0 = t0;
        de.t_end = t0 + EPOCH_S;
        de.deadline = de.t_end + T_REC_S;
        de.owner = d.owner;
        de.owner_inc = views[d.owner].inc;
        de.gen = d.gen_counter;
        de.kv = d.kv;
        const int64_t N = static_cast<int64_t>(sensors_per_domain) * R;
        // Phase III Step 1 (KRM, before collection).
        MeasuredTimer t;
        const Prediction p = pred(d.owner);
        de.plan_cap = p.cap;
        de.plan_risk = p.risk;
        PartitionCosts c = ctx.cal.costs;
        // beta_rec of this owner: measured there, calibrated until then.
        if (const auto it = owner_rec_cost.find(d.owner); it != owner_rec_cost.end()) c.beta_rec = it->second;
        de.plan_beta_rec = c.beta_rec;
        de.plan_a = cfg.slot_policy == SlotPolicy::RiskOnly ? slotOverheadRiskOnly(c)
                                                            : slotOverhead(p.cap, c);
        de.plan_b = reconstructionCoefficient(std::max(p.risk, RISK_PRIOR), static_cast<double>(N), c);
        de.m = cfg.slot_policy == SlotPolicy::Fixed ? cfg.fixed_m
                                                    : optimalSlots(de.plan_a, de.plan_b, cfg.m_max);
        if (de.m < 1 || de.m > std::max(cfg.m_max, cfg.fixed_m))
            throw std::logic_error("m outside [1, m_max]");
        de.plan_cpu_ms = t.ms();
        // Step 2: slots, expected reports, rid = (SID, e, k, q).
        const double slot_len = EPOCH_S / de.m;
        de.E.assign(de.m, {});
        for (int s = 0; s < sensors_per_domain; ++s) {
            const uint64_t gid = d.sensor_gid[s];
            const double phase = u01(seed, kPhase, gid);
            std::vector<uint32_t> per_slot(de.m, 0);
            for (int q = 0; q < R; ++q) {
                Report r;
                r.sensor = static_cast<uint32_t>(s);
                r.q = static_cast<uint32_t>(q);
                r.t_gen = t0 + (q + phase) * EPOCH_S / R;
                r.k = static_cast<uint32_t>(std::min(de.m - 1, static_cast<int>((r.t_gen - t0) / slot_len)));
                r.qk = per_slot[r.k]++;
                r.d = ctx.dataset.value(static_cast<uint64_t>(gid * 7919u + static_cast<uint64_t>(e) * 131u + q) +
                                        static_cast<uint64_t>(u01(seed, kData, gid) * ctx.dataset.size()));
                r.disrupted = u01(seed, kDisrupt, gid, e, q) < cfg.disruption_fraction;
                de.E[r.k].push_back(static_cast<uint32_t>(de.rep.size()));
                de.rep.push_back(r);
            }
        }
        const size_t nr = de.rep.size();
        de.writer.assign(de.m, d.owner);
        de.writer_inc.assign(de.m, views[d.owner].inc);
        de.writer_changed.assign(de.m, 0);
        if (cfg.recovery == Recovery::Ref37 || cfg.recovery == Recovery::Ref38) de.backup = designateBackup(d.owner);
        if (cfg.recovery == Recovery::Ref37) de.rep_held.assign(de.rep.size(), 0);
        de.route.assign(de.m, d.owner);
        de.reg.resize(de.m);
        de.reg_flag.assign(nr, 0);
        de.env.resize(nr);
        de.generated.assign(nr, 0);
        de.acked.assign(nr, 0);
        de.lost_at.assign(nr, -1);
        de.lost_t.assign(nr, -1.0);
        de.resent.assign(nr, 0);
        de.t_admit.assign(nr, -1);
        de.t_regd.assign(nr, -1);
        de.scope_nodes.insert(d.owner);
        nodes[d.owner].ep_assigned[e] += static_cast<int64_t>(nr);
        // KRM admits the manifest only if |E_i,e| d_max < n_P (tex 686-696, 2625-2634).
        if (!ops.pub().sumFits(nr, D_MAX))
            throw std::runtime_error("manifest refused: |E| d_max >= n_P");
        audit.manifests_range_checked++;
        // Manifest M = (i, e, D, E, v) and digest h (KRM).
        CpuTimer tm;
        Bytes man;
        putU32(man, static_cast<uint32_t>(i));
        putU32(man, static_cast<uint32_t>(e));
        putU32(man, static_cast<uint32_t>(de.m));
        putU32(man, de.kv);
        for (int k = 0; k < de.m; ++k)
            for (uint32_t idx : de.E[k]) {
                const Report& r = de.rep[idx];
                putU64(man, d.sensor_gid[r.sensor]);
                putU32(man, static_cast<uint32_t>(k));
                putU32(man, r.qk);
            }
        de.h = sha256(man);
        cpu(KRM, e, tm.ms());
        A(e).sample("selection_latency_ms", de.plan_cpu_ms);
        // Manifest goes to the owner with its plan.
        bytes(e, "b_coord", 4 * 4 + 32 + 4 * de.m);
        // Schedule collection.
        for (uint32_t idx = 0; idx < nr; ++idx) {
            DE* dp = &de;
            at(de.rep[idx].t_gen, [this, dp, idx]() { sensorSend(*dp, idx, false); });
        }
        if (cfg.dmc) {
            for (int k = 0; k < de.m; ++k) {
                DE* dp = &de;
                at(de.slotEnd(k) + SLOT_CLOSE_DELAY_S, [this, dp, k]() { closeSlots(*dp, {k}); });
                at(de.slotEnd(k) + T_CP_S, [this, dp]() { if (!dp->finalized) assess(*dp, false); });
            }
        } else {
            DE* dp = &de;
            at(de.t_end + SLOT_CLOSE_DELAY_S, [this, dp]() {
                std::vector<int> all(dp->m);
                for (int k = 0; k < dp->m; ++k) all[k] = k;
                closeSlots(*dp, all);
            });
            at(de.t_end + T_CP_S, [this, dp]() { if (!dp->finalized) assess(*dp, false); });
        }
        {
            DE* dp = &de;
            at(de.deadline, [this, dp]() { requestFinalize(*dp); });
        }
        audit.domain_epochs++;
        audit.reports_expected += static_cast<int64_t>(nr);
        des[e][i] = std::move(dep);
    }

    // ---- Phase III Step 3: sensors ----------------------------------------
    Bytes aadFor(const DE& de, const Report& r) const {
        Bytes a;
        putU32(a, static_cast<uint32_t>(de.i));
        putU64(a, domains[de.i].sensor_gid[r.sensor]);
        putU32(a, static_cast<uint32_t>(de.e));
        putU32(a, r.k);
        putU32(a, r.qk);
        putU32(a, de.kv);
        return a;
    }

    // A report reached (or was addressed to) a crashed writer.
    void noteLost(DE& de, uint32_t idx, int node) {
        de.lost_at[idx] = node;
        de.lost_t[idx] = now;
        de.resent[idx] = 0;
    }

    void sensorSend(DE& de, uint32_t idx, bool retrans) {
        if (de.finalized) return;
        const Report& r = de.rep[idx];
        Domain& d = domains[de.i];
        if (!de.generated[idx] && cfg.recovery == Recovery::Ref24) {
            // Ref. [24]: the sensor encrypts under Paillier and signs.
            CpuTimer t;
            Envelope& env = de.env[idx];
            env.aad = aadFor(de, r);
            BnPtr c = ops.encrypt(r.d);
            env.ct.assign(ops.pub().ciphertextBytes(), 0);
            if (BN_bn2binpad(c.get(), env.ct.data(), static_cast<int>(env.ct.size())) < 0)
                throw std::runtime_error("ciphertext encoding failed");
            Bytes msg = env.aad;
            msg.insert(msg.end(), env.ct.begin(), env.ct.end());
            env.psig = sensorKey(de.i, r.sensor).sign(msg);
            A(de.e).add("sensor_cpu_ms", t.ms());
            de.generated[idx] = 1;
        }
        if (!de.generated[idx]) {
            CpuTimer t;
            Envelope& env = de.env[idx];
            env.aad = aadFor(de, r);
            const uint64_t ctr = ++d.counter[r.sensor];  // durably advanced first
            switch (keyUsePolicy(d.key_uses[de.kv]++, AEAD_KEY_USE_LIMIT)) {
            case KeyUse::Refuse: throw std::runtime_error("AEAD key used past its limit without rotation");
            case KeyUse::Rotate: d.rotate = true; audit.key_rotations_forced++; break;
            case KeyUse::Ok: break;
            }
            env.nonce = makeNonce(static_cast<uint32_t>(r.sensor), ctr);
            Bytes pt;
            putU32(pt, r.d);
            env.ct = aeadEncrypt(d.keys.at(de.kv), env.nonce, env.aad, pt);
            Bytes mac_in = env.aad;
            mac_in.insert(mac_in.end(), env.nonce.begin(), env.nonce.end());
            mac_in.insert(mac_in.end(), env.ct.begin(), env.ct.end());
            env.tag = hmacSha256(d.auth_keys[r.sensor], mac_in);
            A(de.e).add("sensor_cpu_ms", t.ms());
            de.generated[idx] = 1;
        }
        const size_t sz = de.env[idx].size();
        bytes(de.e, retrans ? "b_rec" : "b_data", sz);
        if (r.disrupted) return;  // link down until after the deadline
        const int target = de.route[r.k];
        Node& n = nodes[target];
        if (retrans && de.lost_at[idx] >= 0) de.resent[idx] = 1;
        if (cfg.recovery == Recovery::Ref37 && !retrans && de.backup >= 0 && de.backup != target) {
            // Passive replica copy of the envelope (Ref. [37] replication).
            bytes(de.e, "b_data", sz);
            A(de.e).add("b_rep", static_cast<double>(sz));
            const int b = de.backup;
            const uint64_t binc = nodes[b].incarnation;
            if (nodes[b].alive) {
                DE* bp = &de;
                at(now + nodes[b].net_s + sz / LINK_BYTES_PER_S, [this, bp, idx, b, binc]() {
                    if (nodes[b].alive && nodes[b].incarnation == binc && !bp->finalized) bp->rep_held[idx] = 1;
                });
            }
        }
        if (!n.alive) {
            noteLost(de, idx, target);
            return;
        }
        const uint64_t inc = n.incarnation;
        DE* dp = &de;
        const double t_sent = now;
        at(now + n.net_s + sz / LINK_BYTES_PER_S, [this, dp, idx, target, inc, t_sent]() {
            if (!nodes[target].alive || nodes[target].incarnation != inc) {
                noteLost(*dp, idx, target);  // in flight when the writer crashed
                return;
            }
            admit(*dp, idx, target, t_sent);
        });
    }

    // Report admission at a fog enclave (Eq. report-validation) and atomic
    // inclusion into the micro-slot aggregate (Eq. atomic-report-inclusion).
    // Completion of an admitted report at node j (service time svc).
    std::function<void()> admitted(DE* dp, uint32_t idx, int j, double t_sent, double svc) {
        return [this, dp, idx, j, t_sent, svc]() {
                DE& de = *dp;
                Node& n = nodes[j];
                n.ep_admitted[de.e]++;
                n.ep_service[de.e] += svc;
                const double lat = now - t_sent;
                n.win_lat += lat;
                n.win_lat_n++;
                if (de.t_admit[idx] < 0) {
                    de.t_admit[idx] = now;
                    audit.reports_admitted++;
                }
                de.rec_cost_sum += svc * 1000.0 + nodes[j].net_s * 1000.0;
                de.rec_cost_n++;
                run_rec_sum += svc * 1000.0 + nodes[j].net_s * 1000.0;
                run_rec_n++;
                LocalSlot& ls = localSlot(localDE(j, de), de.rep[idx].k);
                if (ls.closed) markDirty(de, j, static_cast<int>(de.rep[idx].k));
        };
    }

    // Ref. [24] per-sensor signing keys (created on first use).
    std::map<std::pair<int, uint32_t>, std::unique_ptr<SigningKey>> sensor_keys;
    const SigningKey& sensorKey(int domain, uint32_t sensor) {
        auto& k = sensor_keys[{domain, sensor}];
        if (!k) k = std::make_unique<SigningKey>();
        return *k;
    }

    void admit(DE& de, uint32_t idx, int j, double t_sent) {
        DE* dp = &de;
        enqueue(j, de.e, [this, dp, idx, j, t_sent]() -> Done {
            DE& de = *dp;
            const Report& r = de.rep[idx];
            Node& n = nodes[j];
            if (de.finalized) return {};
            if (de.writer[r.k] != j || !n.keys.count({de.i, de.kv}) || !n.auth.count(de.i)) {
                // Rejected by AuthorizedWriter / missing credentials. This is
                // expected only for a slot whose writer was reassigned (stale
                // route, or the new writer's keys still in flight) or at a
                // node that crashed and restarted without this epoch's keys.
                audit.unauthorized_reports++;
                bool lost_state = false;  // j crashed (enclave state lost) during this epoch
                for (const auto& f : de.fails) lost_state |= f.node == j;
                if (!de.writer_changed[r.k] && !lost_state) audit.unauthorized_unexplained++;
                if (de.writer_changed[r.k] && !lost_state) audit.unauthorized_reassigned++;
                return {};
            }
            LocalDE& L = localDE(j, de);
            if (L.included[idx]) {
                audit.duplicates_rejected++;
                return {};
            }
            CpuTimer t;
            const Envelope& env = de.env[idx];
            const Domain& d = domains[de.i];
            if (cfg.recovery == Recovery::Ref24) {
                // Ref. [24] edge: verify the sensor signature, then aggregate
                // the Paillier ciphertext as received (no decryption).
                Bytes msg = env.aad;
                msg.insert(msg.end(), env.ct.begin(), env.ct.end());
                if (env.aad != aadFor(de, r) || !verifySignature(sensorKey(de.i, r.sensor).pkey(), msg, env.psig)) {
                    audit.auth_failures++;
                    return {t.ms(), nullptr};
                }
                BnPtr c = bnNew();
                if (!BN_bin2bn(env.ct.data(), static_cast<int>(env.ct.size()), c.get()))
                    throw std::runtime_error("ciphertext decoding failed");
                LocalSlot& ls = localSlot(L, r.k);
                ops.mulInto(ls.C.get(), c.get());
                ls.cover.push_back(idx);
                L.included[idx] = 1;
                const double ms = t.ms();
                report_cpu_samples.push_back(ms);
                return {ms, admitted(dp, idx, j, t_sent, ms / 1000.0 / (FOG_SPEED_SCALE * n.speed))};
            }
            Bytes mac_in = env.aad;
            mac_in.insert(mac_in.end(), env.nonce.begin(), env.nonce.end());
            mac_in.insert(mac_in.end(), env.ct.begin(), env.ct.end());
            auto tag = hmacSha256(d.auth_keys[r.sensor], mac_in);
            if (!constantTimeEqual(tag.data(), env.tag.data(), kHmacBytes)) {
                audit.auth_failures++;
                return {t.ms(), nullptr};
            }
            if (env.aad != aadFor(de, r)) {  // ContextValid against the manifest
                audit.auth_failures++;
                return {t.ms(), nullptr};
            }
            Bytes pt;
            if (!aeadDecrypt(n.keys.at({de.i, de.kv}), env.nonce, env.aad, env.ct, pt) || pt.size() != 4) {
                audit.auth_failures++;
                return {t.ms(), nullptr};
            }
            const uint32_t v = static_cast<uint32_t>(pt[0]) | (static_cast<uint32_t>(pt[1]) << 8) |
                               (static_cast<uint32_t>(pt[2]) << 16) | (static_cast<uint32_t>(pt[3]) << 24);
            std::fill(pt.begin(), pt.end(), 0);  // plaintext erased
            if (v > D_MAX) {
                audit.range_rejections++;
                return {t.ms(), nullptr};
            }
            BnPtr c = ops.encrypt(v);
            LocalSlot& ls = localSlot(L, r.k);
            ops.mulInto(ls.C.get(), c.get());
            ls.cover.push_back(idx);
            L.included[idx] = 1;
            const double ms = t.ms();
            report_cpu_samples.push_back(ms);
            return {ms, admitted(dp, idx, j, t_sent, ms / 1000.0 / (FOG_SPEED_SCALE * n.speed))};
        });
    }

    LocalDE& localDE(int j, const DE& de) {
        auto key = std::make_pair(de.i, de.e);
        auto it = nodes[j].local.find(key);
        if (it == nodes[j].local.end()) {
            LocalDE L;
            L.gen = de.gen;
            L.included.assign(de.rep.size(), 0);
            it = nodes[j].local.emplace(key, std::move(L)).first;
        }
        return it->second;
    }
    LocalSlot& localSlot(LocalDE& L, uint32_t k) {
        auto it = L.slots.find(static_cast<int>(k));
        if (it == L.slots.end()) {
            LocalSlot s;
            s.C = ops.identity();
            it = L.slots.emplace(static_cast<int>(k), std::move(s)).first;
        }
        return it->second;
    }

    void markDirty(DE& de, int j, int k) {
        LocalSlot& ls = localSlot(localDE(j, de), static_cast<uint32_t>(k));
        ls.dirty = true;
        if (ls.flush_pending) return;
        ls.flush_pending = true;
        DE* dp = &de;
        const uint64_t inc = nodes[j].incarnation;
        at(now + RECHECKPOINT_DELAY_S, [this, dp, j, k, inc]() {
            if (!nodes[j].alive || nodes[j].incarnation != inc || dp->finalized) return;
            std::vector<int> ks;
            LocalDE& L = localDE(j, *dp);
            // Without DMC the node uploads all of its dirty slots together.
            if (cfg.dmc) {
                ks.push_back(k);
            } else {
                for (auto& [kk, s] : L.slots)
                    if (s.dirty && s.closed) ks.push_back(kk);
            }
            for (int kk : ks) localSlot(L, static_cast<uint32_t>(kk)).flush_pending = false;
            checkpoint(*dp, j, ks);
        });
    }

    // ---- Phase III Step 4: DMC checkpoints --------------------------------
    void closeSlots(DE& de, std::vector<int> ks) {
        if (de.finalized) return;
        std::map<int, std::vector<int>> by_writer;
        for (int k : ks) by_writer[de.writer[k]].push_back(k);
        for (auto& [j, list] : by_writer) {
            if (!nodes[j].alive) continue;
            DE* dp = &de;
            std::vector<int> l = list;
            // The closing job itself stays in FIFO order, so the checkpoint
            // covers every report that was queued before the slot closed.
            const int64_t before = server(j).q_enqueued;
            enqueue(j, de.e, [this, dp, j, l, before]() -> Done {
                if (server(j).q_started < before) audit.slots_closed_early++;
                if (dp->finalized) return {};
                LocalDE& L = localDE(j, *dp);
                for (int k : l) {
                    LocalSlot& s = localSlot(L, static_cast<uint32_t>(k));
                    s.closed = true;
                    s.dirty = true;
                }
                return {0.0, [this, dp, j, l]() { checkpoint(*dp, j, l); }};
            });
        }
    }

    void checkpoint(DE& de, int j, std::vector<int> ks) {
        if (de.finalized || ks.empty()) return;
        DE* dp = &de;
        const int64_t started = server(j).q_started;
        enqueue(j, de.e, [this, dp, j, ks, started]() -> Done {
            DE& de = *dp;
            audit.max_jobs_before_checkpoint =
                std::max(audit.max_jobs_before_checkpoint, server(j).q_started - started);
            if (de.finalized) return {};
            Node& n = nodes[j];
            LocalDE& L = localDE(j, de);
            auto m = std::make_shared<CpMsg>();
            m->writer = j;
            m->key = n.key;
            CpuTimer t;
            const size_t cw = ops.pub().ciphertextBytes();
            for (int k : ks) {
                if (de.writer[k] != j) continue;
                LocalSlot& s = localSlot(L, static_cast<uint32_t>(k));
                if (!s.dirty) continue;
                s.dirty = false;
                CpMsg::Item it;
                it.k = k;
                it.gen = L.gen;
                it.kv = de.kv;
                it.s = ++s.sent_version;
                it.C = bnDup(s.C.get());
                it.cover = s.cover;
                it.h = de.h;
                const size_t before = m->msg.size();
                putU32(m->msg, static_cast<uint32_t>(de.i));
                putU32(m->msg, static_cast<uint32_t>(de.e));
                putU32(m->msg, static_cast<uint32_t>(k));
                putU32(m->msg, it.gen);
                putU32(m->msg, it.kv);
                putU32(m->msg, it.s);
                putBn(m->msg, it.C.get(), cw);
                putU32(m->msg, static_cast<uint32_t>(it.cover.size()));
                for (uint32_t idx : it.cover) {  // rid = (SID, e, k, q)
                    const Report& r = de.rep[idx];
                    putU64(m->msg, domains[de.i].sensor_gid[r.sensor]);
                    putU32(m->msg, r.k);
                    putU32(m->msg, r.qk);
                }
                m->msg.insert(m->msg.end(), it.h.begin(), it.h.end());
                it.blob_bytes = m->msg.size() - before;
                m->items.push_back(std::move(it));
            }
            if (m->items.empty()) return {t.ms(), nullptr};
            m->sig = n.key->sign(m->msg);
            const double ms = t.ms();
            m->fog_ms = ms;
            A(de.e).add("checkpoint_cpu_ms", ms);
            const double t_enq = now;
            return {ms, [this, dp, j, m, t_enq]() {
                DE& de = *dp;
                const size_t sz = m->msg.size() + m->sig.size();
                bytes(de.e, "b_coord", sz);
                A(de.e).add("checkpoint_bytes", static_cast<double>(sz));
                if (cfg.recovery == Recovery::Ref38) A(de.e).add("b_mig", static_cast<double>(sz));  // standby sync
                m->t_sent = now;
                de.c_cp += (now - t_enq) * 1000.0;  // fog part (queue + service)
                const double arr = uplinkArrival(j, sz);
                at(arr, [this, dp, m]() { cloudStore(*dp, m); });
            }};
        }, /*priority=*/true);
    }

    void cloudStore(DE& de, std::shared_ptr<CpMsg> m) {
        DE* dp = &de;
        enqueue(CLOUD, de.e, [this, dp, m]() -> Done {
            CpuTimer t;
            auto dig = sha256(m->msg);
            Bytes rc(dig.begin(), dig.end());
            putU64(rc, static_cast<uint64_t>(now * 1e6));
            Bytes rsig = cloud_key.sign(rc);
            const double ms = t.ms();
            A(dp->e).add("checkpoint_cpu_ms", ms);
            return {ms, [this, dp, m, rc, rsig]() {
                const size_t sz = m->msg.size() + m->sig.size();
                A(dp->e).add("storage_bytes", static_cast<double>(sz));
                bytes(dp->e, "b_coord", rc.size() + rsig.size() + 16);
                at(now + NET_KRM_S, [this, dp, m, rc, rsig]() { krmRegister(*dp, m, rc, rsig); });
            }};
        });
    }

    // Eq. checkpoint-admission.
    void krmRegister(DE& de, std::shared_ptr<CpMsg> m, Bytes rc, Bytes rsig) {
        DE* dp = &de;
        enqueue(KRM, de.e, [this, dp, m, rc, rsig]() -> Done {
            DE& de = *dp;
            CpuTimer t;
            const bool sig_ok = verifySignature(m->key->pkey(), m->msg, m->sig);
            const bool rc_ok = verifySignature(cloud_key.pkey(), rc, rsig);
            auto dig = sha256(m->msg);
            const bool rc_bind = std::equal(dig.begin(), dig.end(), rc.begin());
            if (!sig_ok || !rc_ok || !rc_bind) throw std::runtime_error("checkpoint authentication failed");
            std::vector<std::pair<int, std::vector<uint32_t>>> newly;
            std::vector<int> rejected;
            for (auto& it : m->items) {
                SlotReg& g = de.reg[it.k];
                bool ok = !de.finalized && de.writer[it.k] == m->writer && it.gen == de.gen &&
                          it.kv == de.kv && it.h == de.h && it.s == g.version + 1;
                // Coverage: R_cur subset of R subset of E_k, no duplicates.
                if (ok) {
                    std::vector<char> inR(de.rep.size(), 0);
                    for (uint32_t idx : it.cover) {
                        if (idx >= de.rep.size() || de.rep[idx].k != static_cast<uint32_t>(it.k) || inR[idx]) {
                            audit.coverage_violations++;
                            ok = false;
                            break;
                        }
                        inR[idx] = 1;
                    }
                    if (ok)
                        for (uint32_t idx : g.cover)
                            if (!inR[idx]) {
                                audit.coverage_violations++;
                                ok = false;
                                break;
                            }
                }
                if (!ok) {
                    audit.stale_checkpoints_rejected++;
                    rejected.push_back(it.k);
                    continue;
                }
                std::vector<uint32_t> added;
                for (uint32_t idx : it.cover)
                    if (!de.reg_flag[idx]) added.push_back(idx);
                g.version = it.s;
                g.C = bnDup(it.C.get());
                g.cover = it.cover;
                g.blob_bytes = it.blob_bytes;
                g.src = m;
                audit.checkpoints_registered++;
                newly.emplace_back(it.k, std::move(added));
            }
            // Authenticated inclusion acknowledgments, one per sensor and checkpoint.
            std::map<uint32_t, std::vector<uint32_t>> per_sensor;
            for (auto& [k, added] : newly)
                for (uint32_t idx : added) per_sensor[de.rep[idx].sensor].push_back(idx);
            std::vector<std::pair<uint32_t, size_t>> ack_sizes;
            for (auto& [s, list] : per_sensor) {
                Bytes a;
                putU32(a, static_cast<uint32_t>(de.i));
                putU32(a, static_cast<uint32_t>(de.e));
                for (uint32_t idx : list) {
                    putU32(a, de.rep[idx].k);
                    putU32(a, de.rep[idx].qk);
                }
                auto tag = hmacSha256(domains[de.i].auth_keys[s], a);
                ack_sizes.emplace_back(s, a.size() + tag.size());
            }
            const double ms = t.ms();
            A(de.e).add("checkpoint_cpu_ms", ms);
            return {ms, [this, dp, m, newly, rejected, ack_sizes]() {
                DE& de = *dp;
                for (auto& [k, added] : newly) {
                    for (uint32_t idx : added) {
                        de.reg_flag[idx] = 1;
                        de.n_reg++;
                        de.t_regd[idx] = now;
                    }
                    nodes[m->writer].ep_registered[de.e] += static_cast<int64_t>(added.size());
                    A(de.e).sample("registration_latency_ms", (now - m->t_sent) * 1000.0);
                    de.c_cp += (now - m->t_sent) * 1000.0;
                }
                for (auto& [s, sz] : ack_sizes) bytes(de.e, "b_coord", sz);
                for (auto& [k, added] : newly)
                    for (uint32_t idx : added) {
                        DE* dp2 = &de;
                        at(now + NET_KRM_S, [dp2, idx]() { dp2->acked[idx] = 1; });
                    }
                // Confirmation / rejection to the writer (carries s_cur).
                bytes(de.e, "b_coord", 24 * (newly.size() + rejected.size()));
                if (!rejected.empty()) {
                    const int j = m->writer;
                    const uint64_t inc = nodes[j].incarnation;
                    DE* dp2 = &de;
                    at(now + NET_KRM_S, [this, dp2, j, inc, rejected]() {
                        if (!nodes[j].alive || nodes[j].incarnation != inc || dp2->finalized) return;
                        // Writer resynchronizes with the registered version.
                        LocalDE& L = localDE(j, *dp2);
                        for (int k : rejected) {
                            if (dp2->writer[k] != j) continue;
                            LocalSlot& s = localSlot(L, static_cast<uint32_t>(k));
                            // Resynchronizing only fixes the version and the
                            // generation. If the local state does not contain
                            // the registered cover, it is left over from an
                            // earlier tenure of this node (e.g. a Ref.[38]
                            // failover back to a former owner) and the
                            // restore that is still in flight replaces it;
                            // resending it would shrink the registered cover.
                            {
                                const std::set<uint32_t> have(s.cover.begin(), s.cover.end());
                                bool superset = true;
                                for (uint32_t idx : dp2->reg[k].cover)
                                    if (!have.count(idx)) {
                                        superset = false;
                                        break;
                                    }
                                if (!superset) {
                                    audit.stale_local_resync_skipped++;
                                    continue;
                                }
                            }
                            s.sent_version = dp2->reg[k].version;
                            L.gen = dp2->gen;
                            markDirty(*dp2, j, k);
                        }
                    });
                }
                checkTargets(de);
                if (de.n_reg == static_cast<int64_t>(de.rep.size()) && now >= de.t_end)
                    requestFinalize(de);
            }};
        });
    }

    // ---- Phase IV ---------------------------------------------------------
    void periodicAssessment() {
        if (now > end_time) return;
        at(now + ASSESS_INTERVAL_S, [this]() { periodicAssessment(); });
        if (cfg.scheduler == Scheduler::Ref22 && ++assess_rounds % DQN_FED_PERIOD == 0) federatedAverage();
        // Status_i(t) (tex 1029-1046): critical owners undergo recovery-mode
        // assessment, unavailable ones a failover request; stable owners are
        // not assessed periodically (their missing checkpoint-due reports are
        // still assessed at each checkpoint due time). The external baseline
        // schedulers decide every period by their own rules.
        for (auto& row : des)
            for (auto& dep : row) {
                if (!dep || dep->finalized || now < dep->t0) continue;
                if (!baselineScheduler()) {
                    const NodeStatus st = classify(pred(dep->owner), domains[dep->i].aflto.tau.tau_r);
                    if (!needsAssessment(st)) {
                        audit.assess_skipped_stable++;
                        continue;
                    }
                    if (st == NodeStatus::Critical) audit.assess_critical++;
                    else audit.assess_unavailable++;
                }
                assess(*dep, false);
            }
    }

    double vop(const DE& de, int64_t* due_out = nullptr) const {
        int64_t due = 0, cov = 0;
        for (int k = 0; k < de.m; ++k) {
            const double cp_due = cfg.dmc ? de.slotEnd(k) + T_CP_S : de.t_end + T_CP_S;
            if (cp_due > now) continue;
            for (uint32_t idx : de.E[k]) {
                due++;
                cov += de.reg_flag[idx];
            }
        }
        if (due_out) *due_out = due;
        return operationalCompleteness(cov, due);
    }

    void assess(DE& de, bool detection) {
        DE* dp = &de;
        const double t_enq = now;
        enqueue(KRM, de.e, [this, dp, detection, t_enq]() -> Done {
            DE& de = *dp;
            if (de.finalized) return {};
            if (baselineScheduler() && !detection && ownerLive(de)) {
                // Model inference is scheduling overhead (tex 4095-4098):
                // charged to the KRM; training is reported separately.
                CpuTimer mt;
                const int cand = baselineDecide(de);
                // Exclude training by operation counts, so the inference
                // charge can never be negative.
                const double ms = modelMs(mt.ops() - de.train_ops_pending);
                de.train_ops_pending = OpCounts{};
                A(de.e).sample("scheduler_cpu_ms", ms);
                return {ms, [this, dp, cand, t_enq, ms]() {
                    const double lat_ms = (now - t_enq) * 1000.0;
                    if (lat_ms + 1e-9 < ms) audit.sched_latency_below_cpu++;  // inference not on the clock
                    A(dp->e).sample("scheduling_latency_ms", lat_ms);
                    if (cand >= 0) delegateActive(*dp, cand);
                }};
            }
            CpuTimer t;
            const Domain& d = domains[de.i];
            const Thresholds& tau = d.aflto.tau;
            const int own = de.owner;
            const bool avail = ownerLive(de);
            const Prediction p = pred(own);
            const double v_op = vop(de);
            const bool phi = recoveryRequest(avail, v_op, tau.tau_v);
            const double ru = recoveryUrgency(p.risk, v_op, views[own].rel, avail, wr);
            const bool B = failoverCondition(avail, ru, views[own].rel, tau);
            const RecoveryMode mode = recoveryMode(B, phi, ru, tau);
            de.last_ru = ru;
            de.have_ru = true;
            int cand = -1;
            if (mode == RecoveryMode::Failover || mode == RecoveryMode::Delegation)
                cand = selectCandidate(own, tau, de.i);
            // Ref. [37] / [38]: failover goes to the designated replica / standby.
            if (mode == RecoveryMode::Failover && de.backup >= 0 && de.backup != own &&
                views[de.backup].available && nodes[de.backup].alive)
                cand = de.backup;
            const double ms = t.ms();
            A(de.e).sample("scheduler_cpu_ms", ms);
            return {ms, [this, dp, mode, ru, tau, cand, avail, t_enq, detection, ms]() {
                DE& de = *dp;
                const double lat_ms = (now - t_enq) * 1000.0;
                if (lat_ms + 1e-9 < ms) audit.sched_latency_below_cpu++;
                A(de.e).sample("scheduling_latency_ms", lat_ms);
                (void)detection;
                execute(de, mode, ru, tau, cand, avail);
            }};
        });
    }

    // Resources reserved for another domain are not available to this one;
    // a node reserved for this domain (its standby delegate, tex 1775-1776)
    // stays a candidate for it.
    int selectCandidate(int exclude, const Thresholds& tau, int domain) const {
        int best = -1;
        double best_u = -kInf;
        for (size_t j = 0; j < nodes.size(); ++j) {
            if (static_cast<int>(j) == exclude || (views[j].reserved && views[j].reserved_for != domain)) continue;
            const Prediction p = pred(static_cast<int>(j));
            if (!candidateEligible(views[j].available, views[j].attested, fresh(static_cast<int>(j)), p,
                                   views[j].rel, C_MIN, tau))
                continue;
            const double u = candidateUtility(p, views[j].rel, wr);
            if (u > best_u) {
                best_u = u;
                best = static_cast<int>(j);
            }
        }
        return best;
    }

    void activation(DE& de, bool emergency) {
        if (emergency) de.rc.f++;
        else de.rc.b++;
        de.rc.t_last = now;
        de.rc.active = true;
        de.activations++;
        audit.max_activations_per_domain_epoch =
            std::max<int64_t>(audit.max_activations_per_domain_epoch, de.activations);
    }

    // V_exec (tex 1999-2003) is the fraction of a node's own assigned report
    // contributions that it registers. When slot k changes writer, the new
    // writer is assigned the contributions still missing, not those the
    // previous writer registered. The previous writer, if it is up, is no
    // longer assigned the missing ones, except those already due at a
    // checkpoint: it did fail to deliver these.
    void moveScope(DE& de, int k, int to) {
        const int from = de.writer[k];
        if (from == to) return;
        int64_t missing = 0;
        for (uint32_t idx : de.E[k]) missing += !de.reg_flag[idx];
        nodes[to].ep_assigned[de.e] += missing;
        const double cp_due = cfg.dmc ? de.slotEnd(k) + T_CP_S : de.t_end + T_CP_S;
        if (nodes[from].alive && now < cp_due) nodes[from].ep_assigned[de.e] -= missing;
    }

    // Active delegation: future micro-slots of de move to cand (DSP).
    // guarded = the caller already passed allowNonEmergency.
    bool delegateActive(DE& de, int cand, bool guarded = false) {
        if (de.finalized || cand < 0 || cand == de.owner) return false;
        std::vector<int> future;
        for (int k = 0; k < de.m; ++k)
            if (de.slotStart(k) >= now + DELEGATION_LEAD_S && de.writer[k] == de.owner) future.push_back(k);
        if (future.empty()) return false;
        if (!guarded && !allowNonEmergency(de.rc, now, T_COOL_S, B_MAX, de.deadline)) return false;
        activation(de, false);
        views[cand].reserved = true;
            views[cand].reserved_for = de.i;
        audit.delegations_active++;
        A(de.e).add("delegations_active", 1);
        A(de.e).add("migrations", 1);
        de.rc_target = cand;
        for (int k : future) {
            moveScope(de, k, cand);
            de.writer[k] = cand;
            de.writer_inc[k] = views[cand].inc;
            de.writer_changed[k] = 1;
        }
        de.scope_nodes.insert(cand);
        sendDsp(de, cand, future);
        return true;
    }

    // ---- External baseline schedulers ------------------------------------
    // Ref. [24] has no sensor-side retransmission buffer.
    bool retransOn() const { return cfg.retransmission && cfg.recovery != Recovery::Ref24; }
    // Replica / standby placement of Ref. [37] and Ref. [38]. Both place
    // backups subject to the host's resources, so a node already holding a
    // backup of this epoch is used again only when every node holds as many;
    // ties go to the least loaded node.
    std::vector<int> backups_held;  // per node, designated in the current epoch
    std::vector<std::set<int>> taken_over;  // per node, domains failed over to it in the current epoch
    int designateBackup(int owner) {
        int best = -1;
        for (size_t j = 0; j < nodes.size(); ++j) {
            if (static_cast<int>(j) == owner || !views[j].available || !nodes[j].alive) continue;
            if (best < 0 || backups_held[j] < backups_held[best] ||
                (backups_held[j] == backups_held[best] && views[j].cur.W < views[best].cur.W))
                best = static_cast<int>(j);
        }
        if (best >= 0) {
            backups_held[best]++;
            audit.max_backups_per_node = std::max<int64_t>(audit.max_backups_per_node, backups_held[best]);
        }
        return best;
    }

    bool baselineScheduler() const {
        return cfg.scheduler == Scheduler::Ref22 || cfg.scheduler == Scheduler::Ref37 ||
               cfg.scheduler == Scheduler::Ref38;
    }
    std::vector<int> baselineCandidates(int owner) const {
        std::vector<int> c;
        for (size_t j = 0; j < nodes.size(); ++j)
            if (static_cast<int>(j) != owner && views[j].available && views[j].attested && fresh(static_cast<int>(j)) &&
                !views[j].reserved)
                c.push_back(static_cast<int>(j));
        return c;
    }
    void baselineObserve(int j, const NodeState& s) {
        auto& h = w_hist[j];
        h.push_back(s.W);
        while (static_cast<int>(h.size()) > REF37_HISTORY) h.pop_front();
        ew_fast[j] = REF38_ALPHA_FAST * s.W + (1 - REF38_ALPHA_FAST) * ew_fast[j];
        ew_slow[j] = REF38_ALPHA_SLOW * s.W + (1 - REF38_ALPHA_SLOW) * ew_slow[j];
    }
    double ref37Load(int j) const {  // mean + kappa * std of recent utilization
        const auto& h = w_hist[j];
        if (h.empty()) return views[j].cur.W;
        double m = 0;
        for (double x : h) m += x;
        m /= h.size();
        double v = 0;
        for (double x : h) v += (x - m) * (x - m);
        const double sd = h.size() > 1 ? std::sqrt(v / (h.size() - 1)) : 0.0;
        return m + REF37_KAPPA * sd;
    }
    double ref38Pred(int j) const { return std::max(ew_fast[j], ew_slow[j]); }
    int openDomainsOwned(int j) const {
        int n = 0;
        for (auto& row : des)
            for (auto& dep : row)
                if (dep && !dep->finalized && dep->owner == j && now >= dep->t0) n++;
        return n;
    }
    std::vector<double> dqnState(const DE& de) const {
        const View& v = views[de.owner];
        double others = 0;
        int n = 0;
        for (size_t j = 0; j < nodes.size(); ++j)
            if (static_cast<int>(j) != de.owner && views[j].available) {
                others += views[j].cur.W;
                n++;
            }
        return {v.cur.W, v.cur.Q, v.cur.L, n ? others / n : 0.0, de.priority / 2.0};
    }
    int baselineDecide(DE& de) {
        const int own = de.owner;
        std::vector<int> cand = baselineCandidates(own);
        if (cfg.scheduler == Scheduler::Ref37) {
            const double lo = ref37Load(own);
            if (lo <= REF37_OVERLOAD || cand.empty()) return -1;
            int best = -1;
            double bl = kInf;
            for (int j : cand)
                if (ref37Load(j) < bl) {
                    bl = ref37Load(j);
                    best = j;
                }
            return bl + REF37_MARGIN < lo ? best : -1;
        }
        if (cfg.scheduler == Scheduler::Ref38) {
            const double u = ref38Pred(own);
            if (u <= REF38_ADJ_THRESHOLD || cand.empty()) return -1;
            const double share = u / std::max(1, openDomainsOwned(own));  // this domain's predicted load
            int best = -1;
            double bu = kInf;
            for (int j : cand)
                if (ref38Pred(j) + share < bu) {
                    bu = ref38Pred(j) + share;
                    best = j;
                }
            return bu < u ? best : -1;
        }
        // Ref. [22] FedDQN on the owner's agent.
        if (de.priority < 0) kmeansPriorities(de.e);
        DqnAgent& ag = dqn[own];
        const std::vector<double> s = dqnState(de);
        const auto key = std::make_pair(de.i, de.e);
        CpuTimer train;  // replay training: reported as training_cpu_ms, not charged
        auto it = dqn_pending.find(key);
        if (it != dqn_pending.end()) {
            // Reward of the previous decision on this domain-epoch: lower
            // utilization, queue and latency at its node are better.
            const View& pv = views[it->second.node];
            const double r = -(pv.cur.Q + pv.cur.L + std::max(0.0, pv.cur.W - DQN_TARGET_UTIL));
            DqnAgent& pa = dqn[it->second.node];
            pa.replay.push_back({it->second.s, it->second.a, r, s});
            if (static_cast<int>(pa.replay.size()) > DQN_REPLAY) pa.replay.pop_front();
            for (int b = 0; b < DQN_BATCH && !pa.replay.empty(); ++b) {
                const DqnSample& x = pa.replay[brng() % pa.replay.size()];
                const auto q2 = pa.net.forward(x.s2);
                const double target = x.r + DQN_GAMMA * *std::max_element(q2.begin(), q2.end());
                pa.net.train(x.s, x.a, target, DQN_LR);
            }
            dqn_pending.erase(it);
        }
        const OpCounts train_ops = train.ops();
        A(de.e).add("training_cpu_ms", modelMs(train_ops));
        de.train_ops_pending += train_ops;
        std::sort(cand.begin(), cand.end(), [&](int a, int b) {
            return views[a].cur.W != views[b].cur.W ? views[a].cur.W < views[b].cur.W : a < b;
        });
        int a;
        if (std::uniform_real_distribution<double>(0, 1)(brng) < dqn_eps)
            a = static_cast<int>(brng() % kDqnActions);
        else
            a = ag.net.getBestAction(s);
        dqn_eps = std::max(DQN_EPS_MIN, dqn_eps * DQN_EPS_DECAY);
        ag.decisions++;
        dqn_pending[key] = {s, a, own};
        if (a == 0 || a > static_cast<int>(cand.size())) return -1;
        const int target = cand[static_cast<size_t>(a - 1)];
        dqn_pending[key].node = target;
        return target;
    }
    // Ref. [22] K-means (K = 3) over the epoch's domain tasks, features
    // [expected reports, owner utilization]; clusters ranked by centroid
    // report volume give the task priority.
    void kmeansPriorities(int e) {
        std::vector<DE*> v;
        for (auto& dep : des[e])
            if (dep) v.push_back(dep.get());
        double nmax = 1;
        for (DE* d : v) nmax = std::max(nmax, static_cast<double>(d->rep.size()));
        std::vector<std::array<double, 2>> x;
        for (DE* d : v) x.push_back({d->rep.size() / nmax, views[d->owner].cur.W});
        const int K = std::min<int>(3, static_cast<int>(x.size()));
        std::vector<std::array<double, 2>> c(K);
        std::vector<size_t> order(x.size());
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return x[a][0] < x[b][0]; });
        for (int k = 0; k < K; ++k) c[k] = x[order[(order.size() - 1) * k / std::max(1, K - 1)]];
        std::vector<int> as(x.size(), 0);
        for (int it = 0; it < 100; ++it) {
            bool moved = false;
            for (size_t p = 0; p < x.size(); ++p) {
                int best = 0;
                double bd = kInf;
                for (int k = 0; k < K; ++k) {
                    const double d = std::pow(x[p][0] - c[k][0], 2) + std::pow(x[p][1] - c[k][1], 2);
                    if (d < bd) { bd = d; best = k; }
                }
                if (as[p] != best) { as[p] = best; moved = true; }
            }
            for (int k = 0; k < K; ++k) {
                std::array<double, 2> s{0, 0};
                int n = 0;
                for (size_t p = 0; p < x.size(); ++p)
                    if (as[p] == k) { s[0] += x[p][0]; s[1] += x[p][1]; n++; }
                if (n) c[k] = {s[0] / n, s[1] / n};
            }
            if (!moved) break;
        }
        std::vector<int> rank(K);
        std::iota(rank.begin(), rank.end(), 0);
        std::sort(rank.begin(), rank.end(), [&](int a, int b) { return c[a][0] < c[b][0]; });
        std::vector<int> pr(K);
        for (int r = 0; r < K; ++r) pr[rank[r]] = r;
        for (size_t p = 0; p < v.size(); ++p) v[p]->priority = pr[as[p]];
    }

    // Federated averaging of the node agents (weighted by decisions); the
    // model upload and download are coordination traffic (B_fed).
    void federatedAverage() {
        if (dqn.empty()) return;
        CpuTimer t;
        const size_t P = static_cast<size_t>(dqn[0].net.numParameters());
        std::vector<double> g(P, 0.0);
        double tot = 0;
        int part = 0;
        for (size_t j = 0; j < dqn.size(); ++j) {
            if (!nodes[j].alive) continue;
            const double w = static_cast<double>(std::max<int64_t>(1, dqn[j].decisions));
            const auto wj = dqn[j].net.getWeights();
            for (size_t p = 0; p < P; ++p) g[p] += w * wj[p];
            tot += w;
            part++;
        }
        for (double& x : g) x /= tot;
        countFlops(static_cast<uint64_t>(P) * static_cast<uint64_t>(part + 1));  // weighted sum + scaling
        for (size_t j = 0; j < dqn.size(); ++j)
            if (nodes[j].alive) dqn[j].net.setWeights(g);
        const int e = epochAt(now);
        bytes(e, "b_coord", 2 * P * sizeof(float) * static_cast<size_t>(part));
        A(e).add("b_fed", static_cast<double>(2 * P * sizeof(float) * static_cast<size_t>(part)));
        A(e).add("training_cpu_ms", t.ms());
    }

    void execute(DE& de, RecoveryMode mode, double ru, const Thresholds& tau, int cand, bool avail) {
        de.mode = mode;  // Mode_i(t) carried in the commitment
        if (de.finalized) return;
        for (auto& f : de.fails)
            if (f.owner && !f.fenced && f.t_detect >= 0 && f.node == de.owner) f.assessed = true;
        auto mark = [&](bool no_cand) {
            for (auto& f : de.fails)
                if (f.owner && !f.fenced && f.node == de.owner) (no_cand ? f.blocked_no_cand : f.blocked_guard) = true;
        };
        switch (mode) {
        case RecoveryMode::Normal:
            return;
        case RecoveryMode::Failover: {
            const bool emergency = !avail;
            const bool ok = emergency ? allowEmergency(de.rc, now, B_FAIL, de.deadline)
                                      : allowNonEmergency(de.rc, now, T_COOL_S, B_MAX, de.deadline);
            if (!ok) {
                mark(false);
                return;
            }
            if (cand < 0) {
                audit.no_candidate++;
                mark(true);
                return;
            }
            activation(de, emergency);
            // The replacement's processing resources are reserved before the
            // authorization is issued (tex 1751-1755), as for delegation.
            // Without it, every domain failed over between two telemetry
            // reports would select the same least-loaded node.
            views[cand].reserved = true;
            views[cand].reserved_for = de.i;
            de.rc_target = cand;
            failover(de, cand);
            return;
        }
        case RecoveryMode::MicroRecovery: {
            if (!allowNonEmergency(de.rc, now, T_COOL_S, B_MAX, de.deadline)) return;
            activation(de, false);
            audit.micro_recoveries++;
            A(de.e).add("micro_recoveries", 1);
            microRecovery(de);
            return;
        }
        case RecoveryMode::Delegation: {
            const DelegationKind kind = delegationKind(ru, tau);
            if (kind == DelegationKind::None) return;
            if (!allowNonEmergency(de.rc, now, T_COOL_S, B_MAX, de.deadline)) return;
            if (cand < 0) {
                audit.no_candidate++;
                return;
            }
            if (kind == DelegationKind::Standby) {
                activation(de, false);
                views[cand].reserved = true;
            views[cand].reserved_for = de.i;
                audit.delegations_standby++;
                A(de.e).add("delegations_standby", 1);
                sendDsp(de, cand, {});
                de.rc.active = false;
                return;
            }
            delegateActive(de, cand, /*guarded=*/true);
            return;
        }
        }
    }

    // Layer I: DSP_i(t) and, for active delegation, a signed credential and
    // scoped keys; sensors re-route the delegated slots once installed.
    // DSP_i(t) = (i, e, g, h, m*, {Ref(CP)}, Pred_l, t_exp^del) (tex 1765-1772)
    // and, for active delegation, a signed credential binding domain,
    // recipient, epoch, generation, key version, slots and expiry
    // (tex 1776-1781). The recipient checks the credential before it writes.
    // Delegation traffic is recovery traffic B_del (tex 3744-3750).
    void sendDsp(DE& de, int cand, std::vector<int> slots) {
        DE* dp = &de;
        enqueue(KRM, de.e, [this, dp, cand, slots]() -> Done {
            DE& de = *dp;
            CpuTimer t;
            const Prediction pl = pred(cand);
            const double t_exp = de.t_end;
            DspFields df;
            df.i = static_cast<uint32_t>(de.i);
            df.e = static_cast<uint32_t>(de.e);
            df.g = de.gen;
            df.h = Bytes(de.h.begin(), de.h.end());
            df.m = static_cast<uint32_t>(de.m);
            for (int k = 0; k < de.m; ++k) df.versions.push_back(de.reg[k].version);
            df.cap = pl.cap;
            df.fe = pl.fe;
            df.risk = pl.risk;
            df.t_exp = t_exp;  // t_exp^del
            const Bytes dsp = dspMessage(df);
            Bytes sig = krm_key.sign(dsp);
            Bytes cred, csig;
            if (!slots.empty()) {
                DelegationFields cf;
                cf.i = df.i;
                cf.cand = static_cast<uint32_t>(cand);
                cf.e = df.e;
                cf.g = de.gen;
                cf.kv = de.kv;
                for (int k : slots) cf.slots.push_back(static_cast<uint32_t>(k));
                cf.t_exp = t_exp;
                cred = delegationCredential(cf);
                csig = krm_key.sign(cred);
                audit.delegation_credentials_issued++;
            }
            const double ms = t.ms();
            return {ms, [this, dp, cand, slots, dsp, sig, cred, csig]() {
                DE& de = *dp;
                bytes(de.e, "b_del", dsp.size() + sig.size() + cred.size() + csig.size());
                if (slots.empty()) return;
                provision(de.i, cand, {de.kv}, de.e, "b_del", [this, dp, cand, slots, cred, csig]() {
                    DE& de = *dp;
                    if (de.finalized) return;
                    CpuTimer tv;
                    const CredCheck cc = checkCredential(cred, csig, krm_key.pkey(), kDelRecipientOff, kDelGenOff,
                                                         static_cast<uint32_t>(cand), de.gen, now);
                    cpu(cand, de.e, tv.ms());
                    if (cc == CredCheck::BadSignature) throw std::runtime_error("delegation credential rejected");
                    if (cc == CredCheck::WrongRecipient)
                        throw std::runtime_error("delegation credential bound to another recipient");
                    if (cc != CredCheck::Ok) {
                        // Stale generation or expired credential: the recipient
                        // refuses and reports it; the KRM returns the slots to
                        // the current owner (keys, route update, U_due resend).
                        (cc == CredCheck::StaleGeneration ? audit.delegation_stale : audit.delegation_expired)++;
                        std::vector<int> back;
                        for (int k : slots)
                            if (de.writer[k] == cand) back.push_back(k);
                        de.rc.active = false;
                        if (!back.empty())
                            at(now + NET_KRM_S, [this, dp, back]() {
                                if (!dp->finalized) reassignOrphans(*dp, back);
                            });
                        return;
                    }
                    audit.delegation_credentials_verified++;
                    LocalDE& L = localDE(cand, de);
                    L.gen = de.gen;
                    routeUpdate(de, slots, cand, "b_del");
                    de.rc.active = false;
                });
            }};
        });
    }

    void routeUpdate(DE& de, const std::vector<int>& slots, int node, const char* cat) {
        CpuTimer t;
        Bytes rt;
        putU32(rt, static_cast<uint32_t>(de.i));
        putU32(rt, static_cast<uint32_t>(de.e));
        putU32(rt, static_cast<uint32_t>(node));
        putU32(rt, de.gen);
        for (int k : slots) putU32(rt, static_cast<uint32_t>(k));
        Bytes sig = krm_key.sign(rt);
        cpu(KRM, de.e, t.ms());
        bytes(de.e, cat, (rt.size() + sig.size()) * static_cast<size_t>(sensors_per_domain));
        DE* dp = &de;
        at(now + NET_KRM_S, [dp, slots, node]() {
            // A route update names the writer it was issued for. If the KRM
            // has reassigned the slot since (e.g. a delegation decided while
            // an orphan restore was still in flight), this update is stale and
            // must not overwrite the newer route: sensors would keep sending,
            // and resending U_due, to a node that no longer writes the slot.
            //
            // An update is stale only if a newer one already routes the slot
            // to its current writer. If the route still names some other node
            // (e.g. a crashed writer, because the writer changed again while
            // this restore finished), the update is applied: the U_due resend
            // that travels with it must not go to a dead node.
            for (int k : slots)
                if (dp->writer[k] == node || dp->route[k] != dp->writer[k]) dp->route[k] = node;
        });
    }

    // Retransmission request for the given missing reports; sensors resend
    // buffered envelopes (original nonce and ciphertext).
    void requestRetransmission(DE& de, const std::vector<uint32_t>& missing) {
        if (missing.empty()) return;
        std::map<uint32_t, int> per_sensor;
        for (uint32_t idx : missing) per_sensor[de.rep[idx].sensor]++;
        for (auto& [s, cnt] : per_sensor) bytes(de.e, "b_rec", 16 + 8 * cnt + kHmacBytes);
        DE* dp = &de;
        at(now + NET_KRM_S, [this, dp, missing]() {
            if (!retransOn()) return;
            for (uint32_t idx : missing) {
                if (dp->finalized || !dp->generated[idx] || dp->acked[idx] || dp->reg_flag[idx]) continue;
                sensorSend(*dp, idx, true);
            }
        });
    }

    // Layer II: selective micro-slot recovery of missing checkpoint-due reports.
    void microRecovery(DE& de) {
        std::vector<uint32_t> miss;
        std::vector<int> orphan;
        for (int k = 0; k < de.m; ++k) {
            const double cp_due = cfg.dmc ? de.slotEnd(k) + T_CP_S : de.t_end + T_CP_S;
            if (cp_due > now) continue;
            bool any = false;
            for (uint32_t idx : de.E[k])
                if (!de.reg_flag[idx]) {
                    miss.push_back(idx);
                    any = true;
                }
            if (any && !writerLive(de, k)) orphan.push_back(k);
        }
        if (!orphan.empty()) {
            reassignOrphans(de, orphan);
        }
        requestRetransmission(de, miss);
        // A closed slot whose writer still holds unregistered inclusions
        // re-checkpoints them.
        for (int k = 0; k < de.m; ++k) {
            const int j = de.writer[k];
            if (!nodes[j].alive) continue;
            auto it = nodes[j].local.find({de.i, de.e});
            if (it == nodes[j].local.end()) continue;
            auto s = it->second.slots.find(k);
            if (s != it->second.slots.end() && s->second.closed && s->second.cover.size() > de.reg[k].cover.size())
                markDirty(de, j, k);
        }
        de.rc.active = false;
    }

    // Slots whose (delegate) writer became unavailable go back to the owner,
    // which restores their registered checkpoints.
    void reassignOrphans(DE& de, const std::vector<int>& slots) {
        const int own = de.owner;
        if (!ownerLive(de)) return;  // handled by failover
        for (int k : slots) {
            moveScope(de, k, own);
            de.writer[k] = own;
            de.writer_inc[k] = de.owner_inc;
            de.writer_changed[k] = 1;
        }
        transferSlots(de, slots, own, nullptr);
    }

    // Layer III: reliability-aware failover (Eq. ownership-transition).
    void failover(DE& de, int cand) {
        const int old = de.owner;
        Domain& d = domains[de.i];
        // Fencing of this domain-epoch (RCState_{i,e}); other open epochs of
        // the domain are assessed, guarded and failed over on their own.
        std::vector<DE*> affected = {&de};
        d.gen_counter++;
        if (d.owner == old && old == d.home) d.left_by_outage = !views[old].available;
        if (d.owner == old) d.owner = cand;
        taken_over[cand].insert(de.i);
        audit.max_domains_taken_over =
            std::max<int64_t>(audit.max_domains_taken_over, static_cast<int64_t>(taken_over[cand].size()));
        d.rotate = true;  // fresh key for subsequent epochs
        audit.failovers++;
        if (cand == de.backup) audit.backup_failovers++;
        for (DE* x : affected) {
            x->gen = d.gen_counter;
            x->owner = cand;
            x->scope_nodes.insert(cand);
            // Slots the old owner wrote, slots of unavailable delegates, and
            // slots whose delegation was still in flight: their route still
            // names the old owner because the delegate has not verified its
            // credential yet. That credential carries the old generation and
            // will be refused, so until the refusal reaches the KRM sensors
            // would keep sending these slots to the failed owner. They move
            // to the new owner with the rest.
            std::vector<int> slots;
            for (int k = 0; k < x->m; ++k) {
                const bool inflight = x->route[k] == old && x->writer[k] != old && writerLive(*x, k);
                if (x->writer[k] == old || !writerLive(*x, k) || inflight) {
                    slots.push_back(k);
                    if (inflight) audit.failover_inflight_slots++;
                }
            }
            x->owner_inc = views[cand].inc;
            for (int k : slots) {
                moveScope(*x, k, cand);
                x->writer[k] = cand;
                x->writer_inc[k] = views[cand].inc;
                x->writer_changed[k] = 1;
            }
            A(x->e).add("failovers", 1);
            A(x->e).add("migrations", 1);
            FailRec* fr = nullptr;
            for (auto& f : x->fails)
                if (f.node == old && !f.fenced) fr = &f;
            if (fr) {
                fr->fenced = true;
                fr->t_fence = now;
                int64_t cp = 0;
                for (uint32_t idx : fr->target) cp += x->reg_flag[idx];
                fr->n_cp = cp;
            }
            // Surviving delegates receive credentials for the new generation.
            std::set<int> delegates;
            for (int k = 0; k < x->m; ++k)
                if (x->writer[k] != cand) delegates.insert(x->writer[k]);
            for (int dj : delegates) {
                bytes(x->e, "b_rec", 64 + 72);
                DE* xp = x;
                const uint64_t inc = nodes[dj].incarnation;
                at(now + NET_KRM_S, [this, xp, dj, inc]() {
                    if (!nodes[dj].alive || nodes[dj].incarnation != inc || xp->finalized) return;
                    localDE(dj, *xp).gen = xp->gen;
                });
            }
            transferSlots(*x, slots, cand, fr);
        }
    }

    // RC_i issuance, key provisioning, checkpoint restoration, routing update
    // and retransmission of the missing due reports.
    void transferSlots(DE& de, std::vector<int> slots, int cand, FailRec* fr) {
        DE* dp = &de;
        const size_t fr_idx = fr ? static_cast<size_t>(fr - de.fails.data()) : SIZE_MAX;
        enqueue(KRM, de.e, [this, dp, slots, cand, fr_idx]() -> Done {
            DE& de = *dp;
            CpuTimer t;
            Bytes rc;
            putBytes(rc, Bytes{'R', 'E', 'C'});
            putU32(rc, static_cast<uint32_t>(de.i));
            putU32(rc, static_cast<uint32_t>(cand));
            putU32(rc, static_cast<uint32_t>(de.e));
            putU32(rc, de.gen);
            putU32(rc, de.kv);
            for (int k : slots) putU32(rc, static_cast<uint32_t>(k));
            putU64(rc, static_cast<uint64_t>(de.deadline * 1e6));  // t_exp^rec
            Bytes sig = krm_key.sign(rc);
            // FSM_i(t) = (i, e, g, M, {Ref(CP)}) built from I_rec (tex 1903-1912)
            // and signed by the KRM; Ref(CP) = (k, version, H(CP)).
            FsmFields ff;
            ff.i = static_cast<uint32_t>(de.i);
            ff.e = static_cast<uint32_t>(de.e);
            ff.g = de.gen;
            ff.h = Bytes(de.h.begin(), de.h.end());
            for (int k = 0; k < de.m; ++k) {
                const SlotReg& g = de.reg[k];
                if (g.version == 0) continue;
                const auto dg = sha256(g.src ? g.src->msg : Bytes{});
                ff.refs.push_back({static_cast<uint32_t>(k), g.version, Bytes(dg.begin(), dg.end())});
            }
            const Bytes fsm = fsmMessage(ff);
            Bytes fsig = krm_key.sign(fsm);
            const double ms = t.ms();
            return {ms, [this, dp, slots, cand, fr_idx, rc, sig, fsm, fsig]() {
                DE& de = *dp;
                bytes(de.e, "b_rec", rc.size() + sig.size() + fsm.size() + fsig.size());
                if (fr_idx != SIZE_MAX) de.fails[fr_idx].t_owner = now + NET_KRM_S;
                const uint64_t inc = nodes[cand].incarnation;
                at(now + NET_KRM_S, [this, dp, slots, cand, fr_idx, rc, sig, fsm, fsig, inc]() {
                    if (!nodes[cand].alive || nodes[cand].incarnation != inc) return;
                    enqueue(cand, dp->e, [this, dp, slots, cand, fr_idx, rc, sig, fsm, fsig]() -> Done {
                        if (dp->finalized) return {};
                        CpuTimer t2;
                        // Valid_rec (tex 2802-2812): KRM signature, recipient
                        // binding, current generation, not expired; and the
                        // signed FSM the replacement restores from.
                        const CredCheck cc = checkCredential(rc, sig, krm_key.pkey(), kRecRecipientOff, kRecGenOff,
                                                             static_cast<uint32_t>(cand), dp->gen, now);
                        if (cc == CredCheck::BadSignature) throw std::runtime_error("recovery credential rejected");
                        if (cc == CredCheck::WrongRecipient)
                            throw std::runtime_error("recovery credential bound to another recipient");
                        if (cc != CredCheck::Ok) {
                            // Superseded (newer generation) or expired: refused.
                            (cc == CredCheck::StaleGeneration ? audit.recovery_cred_stale : audit.recovery_cred_expired)++;
                            return {t2.ms(), nullptr};
                        }
                        // The FSM was signed with the credential under the same
                        // generation, so a current credential implies a current FSM.
                        if (!checkFsm(fsm, fsig, krm_key.pkey(), static_cast<uint32_t>(dp->i),
                                      static_cast<uint32_t>(dp->e), dp->gen))
                            throw std::runtime_error("failover state manifest rejected");
                        const double ms2 = t2.ms();
                        audit.recovery_creds_verified++;
                        return {ms2, [this, dp, slots, cand, fr_idx]() {
                            if (dp->finalized) return;
                            std::vector<uint32_t> versions = {dp->kv};
                            provision(dp->i, cand, versions, dp->e, "b_rec", [this, dp, slots, cand, fr_idx]() {
                                if (fr_idx != SIZE_MAX) dp->fails[fr_idx].t_key = now;
                                restore(*dp, slots, cand, fr_idx);
                            });
                        }};
                    });
                });
            }};
        });
    }

    void restore(DE& de, std::vector<int> slots, int cand, size_t fr_idx) {
        // Fetch registered checkpoints from durable storage.
        size_t sz = 0;
        for (int k : slots) sz += de.reg[k].blob_bytes + 72;
        bytes(de.e, "b_rec", sz);
        DE* dp = &de;
        const uint64_t inc = nodes[cand].incarnation;
        at(now + NET_FOG_CLOUD_S + sz / LINK_BYTES_PER_S, [this, dp, slots, cand, fr_idx, inc]() {
            if (!nodes[cand].alive || nodes[cand].incarnation != inc || dp->finalized) return;
            enqueue(cand, dp->e, [this, dp, slots, cand, fr_idx]() -> Done {
                DE& de = *dp;
                if (de.finalized) return {};
                CpuTimer t;
                LocalDE& L = localDE(cand, de);
                L.gen = de.gen;
                for (int k : slots) {
                    if (de.writer[k] != cand) continue;
                    const SlotReg& g = de.reg[k];
                    // The restoring node may already be this slot's writer
                    // with live local state that is ahead of the registry,
                    // e.g. slots returned to an owner that kept admitting
                    // them (reassignOrphans) and whose own checkpoint is
                    // still in flight. That state already contains the
                    // registered one (same writer lineage, cover is a
                    // superset), so it is kept; overwriting it would drop
                    // admitted reports and make the next checkpoint shrink
                    // below the registered cover.
                    {
                        auto cur = L.slots.find(k);
                        if (cur != L.slots.end() && cur->second.sent_version >= g.version) {
                            const std::set<uint32_t> have(cur->second.cover.begin(), cur->second.cover.end());
                            bool superset = true;
                            for (uint32_t idx : g.cover)
                                if (!have.count(idx)) {
                                    superset = false;
                                    break;
                                }
                            if (superset) continue;
                        }
                    }
                    LocalSlot s;
                    if (g.version > 0) {
                        if (!g.C || !g.src) throw std::logic_error("registered checkpoint without state");
                        // Verify the stored checkpoint's writer signature.
                        if (!verifySignature(g.src->key->pkey(), g.src->msg, g.src->sig))
                            throw std::runtime_error("restored checkpoint rejected");
                        s.C = bnDup(g.C.get());
                        s.cover = g.cover;
                    } else {
                        s.C = ops.identity();
                    }
                    s.sent_version = g.version;
                    const double cp_due = cfg.dmc ? de.slotEnd(k) + SLOT_CLOSE_DELAY_S
                                                  : de.t_end + SLOT_CLOSE_DELAY_S;
                    s.closed = now >= cp_due;
                    // Previous local inclusions of this slot are superseded.
                    for (uint32_t idx : de.E[k]) L.included[idx] = 0;
                    for (uint32_t idx : s.cover) L.included[idx] = 1;
                    L.slots[k] = std::move(s);
                }
                const double ms = t.ms();
                return {ms, [this, dp, slots, cand, fr_idx]() {
                    DE& de = *dp;
                    if (fr_idx != SIZE_MAX) de.fails[fr_idx].t_restore = now;
                    // Ready -> KRM routing update and retransmission of U_due.
                    at(now + NET_KRM_S, [this, dp, slots, cand]() {
                        DE& de = *dp;
                        if (de.finalized) return;
                        routeUpdate(de, slots, cand, "b_rec");
                        // Sensors apply the new route and retransmit their
                        // missing envelopes together (tex 1944-1946). The
                        // retransmission set is U_due = E_due \ R over the
                        // whole domain-epoch (tex 1540-1548), not only the
                        // transferred slots: a report sent to the failed
                        // writer on a stale route (e.g. a slot delegated
                        // away just before the crash) is missing too. Every
                        // report generated before the update reaches the
                        // sensors counts as due; acknowledged envelopes are
                        // not resent (requestRetransmission).
                        std::vector<uint32_t> miss;
                        const double arrival = now + NET_KRM_S;
                        const bool replica = cfg.recovery == Recovery::Ref37 && cand == de.backup;
                        const std::set<int> moved(slots.begin(), slots.end());
                        for (int k = 0; k < de.m; ++k)
                            for (uint32_t idx : de.E[k]) {
                                if (de.reg_flag[idx] || de.rep[idx].t_gen > arrival) continue;
                                if (replica && moved.count(k) && de.rep_held[idx]) {
                                    de.resent[idx] = 1;          // re-included from the replica copy
                                    admit(de, idx, cand, now);   // local, no sensor traffic
                                    audit.replica_reincluded++;
                                } else {
                                    if (!moved.count(k) && de.lost_at[idx] >= 0) audit.lost_outside_moved++;
                                    miss.push_back(idx);
                                }
                            }
                        requestRetransmission(de, miss);
                        de.rc.active = false;
                        // Slots already closed are re-checkpointed by the new writer.
                        for (int k : slots) {
                            const double cp_due = cfg.dmc ? de.slotEnd(k) + SLOT_CLOSE_DELAY_S
                                                          : de.t_end + SLOT_CLOSE_DELAY_S;
                            if (now >= cp_due) markDirty(de, cand, k);
                        }
                    });
                }};
            });
        });
    }

    void crash(int j) {
        Node& n = nodes[j];
        if (!n.alive) return;
        n.alive = false;
        n.incarnation++;
        n.srv = Server{};
        n.local.clear();
        n.keys.clear();
        n.auth.clear();
        audit.nodes_failed++;
        const int e = epochAt(now);
        n.ep_outage[e] = 1;
        // Ground-truth outage bookkeeping for the recovery metrics.
        for (auto& row : des)
            for (auto& dep : row) {
                // A domain-epoch whose state is already frozen (deadline
                // reached or fully covered) is not interrupted: the crash
                // leaves nothing to recover. A mid-epoch crash falls exactly
                // on the previous epoch's deadline (T_rec = Delta / 2), and
                // counting it would add an outage of zero recovery time.
                if (!dep || dep->finalized) continue;
                if (dep->finalize_queued) {
                    audit.crashes_after_freeze++;
                    continue;
                }
                DE& de = *dep;
                bool involved = de.owner == j;
                for (int k = 0; k < de.m && !involved; ++k) involved = de.writer[k] == j;
                if (!involved) continue;
                FailRec f;
                f.node = j;
                f.t_fail = now;
                audit.min_outage_window_s = std::min(audit.min_outage_window_s, de.deadline - now);
                f.owner = de.owner == j;
                for (uint32_t idx = 0; idx < de.rep.size(); ++idx)
                    if (de.rep[idx].t_gen <= now) f.target.push_back(idx);
                f.n_due = static_cast<int64_t>(f.target.size());
                int64_t cp = 0;
                for (uint32_t idx : f.target) cp += de.reg_flag[idx];
                f.n_cp = cp;  // refreshed at fencing
                de.fails.push_back(std::move(f));
            }
    }

    void checkTargets(DE& de) {
        for (auto& f : de.fails) {
            if (f.t_target >= 0) continue;
            bool all = true;
            for (uint32_t idx : f.target)
                if (!de.reg_flag[idx]) {
                    all = false;
                    break;
                }
            if (all) f.t_target = now;
        }
    }

    // ---- Phase IV Step 7 + finalization ------------------------------------
    void requestFinalize(DE& de) {
        if (de.finalized || de.finalize_queued) return;
        de.finalize_queued = true;
        de.t_freeze = now;  // registrations queued after this are rejected (finalized)
        DE* dp = &de;
        enqueue(KRM, de.e, [this, dp]() -> Done {
            DE& de = *dp;
            CpuTimer t;
            BnPtr C = ops.identity();
            std::vector<char> inR(de.rep.size(), 0);
            int64_t nR = 0;
            for (int k = 0; k < de.m; ++k) {
                if (de.reg[k].version == 0) continue;
                ops.mulInto(C.get(), de.reg[k].C.get());
                for (uint32_t idx : de.reg[k].cover) {
                    if (inR[idx]) audit.coverage_violations++;
                    inR[idx] = 1;
                    nR++;
                }
            }
            uint64_t dec = 0;
            if (cfg.verify_decrypt) dec = ctx.paillier.decrypt(C.get());
            // T_i(t) = (i, e, g, Owner, h, C_final, R_final, V_rec, Mode,
            // Rel(t+1), RecStatus) (tex 2081-2090), signed by the KRM.
            const bool complete = nR == static_cast<int64_t>(de.rep.size());
            CommitFields tf;
            tf.i = static_cast<uint32_t>(de.i);
            tf.e = static_cast<uint32_t>(de.e);
            tf.g = de.gen;
            tf.owner = static_cast<uint32_t>(de.owner);
            tf.h = Bytes(de.h.begin(), de.h.end());
            putBn(tf.C, C.get(), ops.pub().ciphertextBytes());
            {
                Bytes rset;  // R_final as its report identifiers (k, q_k), committed by digest
                for (uint32_t idx = 0; idx < de.rep.size(); ++idx)
                    if (inR[idx]) {
                        putU32(rset, de.rep[idx].k);
                        putU32(rset, de.rep[idx].qk);
                    }
                const auto rd = sha256(rset);
                tf.n_r = static_cast<uint64_t>(nR);
                tf.r_digest = Bytes(rd.begin(), rd.end());
            }
            tf.v_rec = static_cast<double>(nR) / de.rep.size();
            tf.mode = static_cast<uint32_t>(de.mode);
            tf.rel = views[de.owner].rel;  // Rel(t+1)
            tf.complete = complete;        // RecStatus: complete / partial
            const Bytes cm = commitmentMessage(tf);
            Bytes sig = krm_key.sign(cm);
            const double ms = t.ms();
            uint64_t truth = 0;
            for (uint32_t idx = 0; idx < de.rep.size(); ++idx)
                if (inR[idx]) truth += de.rep[idx].d;
            return {ms, [this, dp, nR, dec, truth, cm, sig]() {
                // The cloud accepts (T, sigma) after verifying the signature,
                // the finalized ownership generation and epoch-level
                // uniqueness (tex 2097-2099).
                DE& de = *dp;
                CpuTimer tc;
                const CommitCheck cc = checkCommitment(cm, sig, krm_key.pkey(), de.gen, cloud_commits);
                cpu(CLOUD, de.e, tc.ms());
                if (cc != CommitCheck::Ok) throw std::runtime_error("cloud rejected the commitment");
                audit.commitments_verified++;
                finalize(de, nR, dec, truth, cm.size() + sig.size());
            }};
        });
    }

    void finalize(DE& de, int64_t nR, uint64_t dec, uint64_t truth, size_t commit_bytes) {
        de.finalized = true;
        const int e = de.e;
        EpochAcc& a = A(e);
        const double N = static_cast<double>(de.rep.size());
        const double v_rec = nR / N;
        const bool succ = nR == static_cast<int64_t>(de.rep.size());
        // Commit_j: authenticated finalization of the state frozen no later
        // than the deadline (tex 4431-4433); the cloud verified it above.
        const bool commit = committedBy(de.t_freeze, de.deadline);
        bytes(e, "b_coord", commit_bytes);
        if (nR != de.n_reg) audit.coverage_violations++;
        a.sample("v_rec", v_rec);
        a.sample("succ", succ ? 1.0 : 0.0);
        if (cfg.verify_decrypt) {
            const double es = std::fabs(static_cast<double>(dec) - static_cast<double>(truth));
            audit.decrypted_aggregates++;
            if (es != 0.0) audit.nonzero_sum_errors++;
            a.sample("e_sum", es);
            if (succ) {
                audit.sum_checks_complete++;
                a.sample("e_sum_complete", es);
            }
        }
        a.sample("a_complete", (commit && succ) ? 1.0 : 0.0);
        a.sample("frac_uncommitted", commit ? 0.0 : 1.0);
        a.sample("frac_complete", (commit && succ) ? 1.0 : 0.0);
        for (auto [tau_app, name] : {std::pair<double, const char*>{0.90, "090"}, {0.95, "095"}, {1.00, "100"}}) {
            const bool accept = v_rec >= tau_app - 1e-12;
            a.sample(std::string("a_service_") + name, (commit && accept) ? 1.0 : 0.0);
            a.sample(std::string("frac_partial_accepted_") + name, (commit && !succ && accept) ? 1.0 : 0.0);
            a.sample(std::string("frac_partial_rejected_") + name, (commit && !succ && !accept) ? 1.0 : 0.0);
        }
        a.sample("aggregation_latency_ms", (now - de.t_end) * 1000.0);
        a.sample("m_selected", de.m);
        a.sample("plan_cap", de.plan_cap);
        a.add("training_cpu_ms", 0.0);  // present for every scheduler (Ref22 adds its training)
        a.sample("plan_risk", de.plan_risk);
        a.sample("plan_a", de.plan_a);
        a.sample("plan_b", de.plan_b);
        a.sample("j_pred", partitionObjective(de.m, de.plan_a, de.plan_b));
        // A slot whose checkpoint never registered contributes its elapsed
        // checkpointing time censored at finalization (not zero).
        for (int k = 0; k < de.m; ++k)
            if (de.reg[k].version == 0) {
                const double close = (cfg.dmc ? de.slotEnd(k) : de.t_end) + SLOT_CLOSE_DELAY_S;
                de.c_cp += std::max(0.0, now - close) * 1000.0;
                a.add("unregistered_slots", 1);
            }
        // Conditional reconstruction cost of one slot: |E|/m reports at the
        // measured per-report cost of this domain-epoch (or of the run so far
        // when nothing was admitted here, e.g. an owner lost before any
        // admission).
        if (de.rec_cost_n == 0) a.add("instances_without_admission", 1);
        const double per_report = de.rec_cost_n > 0 ? de.rec_cost_sum / de.rec_cost_n
                                                    : (run_rec_n > 0 ? run_rec_sum / run_rec_n : 0.0);
        if (de.rec_cost_n > 0) {
            const auto [it, first] = owner_rec_cost.try_emplace(de.owner, per_report);
            if (!first) it->second = w2.alpha * per_report + (1.0 - w2.alpha) * it->second;
        }
        const double c_rec = N * per_report / de.m;
        a.sample("c_cp", de.c_cp);
        a.sample("c_rec", c_rec);
        a.sample("j_obs", de.c_cp + de.plan_risk * c_rec);
        instances.push_back({de.e, de.i, de.m, de.plan_risk, de.c_cp + de.plan_risk * c_rec, de.c_cp, c_rec,
                             de.owner, de.plan_b, de.plan_beta_rec, per_report});
        int64_t miss = 0;
        double incl_sum = 0;
        int64_t incl_n = 0;
        for (uint32_t idx = 0; idx < de.rep.size(); ++idx) {
            if (de.t_admit[idx] < 0 || de.t_admit[idx] - de.rep[idx].t_gen > L_MAX_S) miss++;
            if (de.t_regd[idx] >= 0) {
                incl_sum += de.t_regd[idx] - de.rep[idx].t_gen;
                incl_n++;
            }
        }
        a.sample("deadline_miss_ratio", miss / N);
        if (incl_n > 0) a.sample("inclusion_latency_ms", incl_sum / incl_n * 1000.0);
        a.add("included_reports", static_cast<double>(nR));
        // Every report lost at a crashed writer whose slots were restored
        // elsewhere must have been resent (tex 1944-1946), unless already
        // covered by a registered checkpoint.
        if (retransOn())
            for (uint32_t idx = 0; idx < de.rep.size(); ++idx) {
                if (de.lost_at[idx] < 0 || de.resent[idx] || de.reg_flag[idx]) continue;
                // The outage the report was lost in is the latest crash of
                // that node at or before the loss; a node can crash again
                // (after restarting) inside the same recovery window, and a
                // restore of an earlier outage does not cover a later loss.
                const FailRec* in = nullptr;
                for (const auto& f : de.fails)
                    if (f.node == de.lost_at[idx] && f.t_fail <= de.lost_t[idx] && (!in || f.t_fail >= in->t_fail)) in = &f;
                const bool restored = in && in->t_restore >= 0 && in->t_restore + NET_KRM_S < de.deadline;
                if (restored) audit.lost_not_resent++;
                else
                    for (const auto& f : de.fails)
                        if (&f != in && f.node == de.lost_at[idx] && f.t_restore >= 0 && f.t_restore + NET_KRM_S < de.deadline) {
                            audit.lost_in_later_outage++;
                            break;
                        }
            }
        for (auto& f : de.fails) {
            if (f.owner) {
                // Every outage of an owner must end in a fenced failover or in
                // one of the outcomes the Phase IV guards allow.
                audit.owner_crashes++;
                if (f.fenced) audit.owner_crashes_fenced++;
                else if (f.t_detect < 0) audit.owner_crashes_undetected++;
                else if (f.blocked_no_cand) audit.owner_crashes_no_candidate++;
                else if (f.blocked_guard) audit.owner_crashes_guard_blocked++;
                else if (!f.assessed) audit.owner_crashes_unassessed++;
                else audit.owner_crashes_unexplained++;
            }
            const double tt = f.t_target >= 0 ? f.t_target : de.deadline;
            const bool missed = f.t_target < 0;
            a.sample("recovery_latency_ms", (tt - f.t_fail) * 1000.0);
            a.sample("recovery_deadline_miss", missed ? 1.0 : 0.0);
            if (f.t_detect >= 0) a.sample("detection_latency_ms", (f.t_detect - f.t_fail) * 1000.0);
            if (f.t_owner >= 0 && f.t_detect >= 0) a.sample("ownership_latency_ms", (f.t_owner - f.t_detect) * 1000.0);
            if (f.t_key >= 0 && f.t_owner >= 0) a.sample("key_provisioning_latency_ms", (f.t_key - f.t_owner) * 1000.0);
            if (f.t_restore >= 0 && f.t_key >= 0) a.sample("restore_latency_ms", (f.t_restore - f.t_key) * 1000.0);
            if (f.t_restore >= 0) a.sample("reconstruction_latency_ms", (tt - f.t_restore) * 1000.0);
            if (f.n_due > 0) {
                a.sample("g_reuse", static_cast<double>(f.n_cp) / f.n_due);
                a.sample("n_due", static_cast<double>(f.n_due));
                a.sample("n_cp", static_cast<double>(f.n_cp));
                a.sample("n_rec", static_cast<double>(f.n_due - f.n_cp));
                int64_t succ_rec = 0;
                for (uint32_t idx : f.target) succ_rec += de.reg_flag[idx];
                a.sample("n_rec_success", static_cast<double>(succ_rec - f.n_cp));
                a.sample("v_target", static_cast<double>(succ_rec) / f.n_due);
            }
        }
        // Release sensor buffers (retention deadline reached or acknowledged).
        de.env.clear();
        de.env.shrink_to_fit();
        for (auto& g : de.reg) g.C.reset();
        for (auto& nd : nodes) nd.local.erase({de.i, de.e});
        if (++finalized_count[e] == static_cast<int>(domains.size())) epochFinalized(e);
    }

    void epochEnd(int e) {
        for (auto& nd : nodes) nd.ep_alive_end[e] = nd.alive ? 1 : 0;
    }

    // All domains of epoch e are final: reliability (Step 7), AFLTO (Phase V),
    // workload imbalance (Exp2).
    void epochFinalized(int e) {
        EpochAcc& a = A(e);
        for (auto& nd : nodes) {
            View& v = views[nd.id];
            const bool outage = nd.ep_outage[e];
            if (outage) {
                v.rel = reliabilityUpdate(v.rel, true, 0.0, wr);
            } else if (nd.ep_assigned[e] > 0) {
                const double vx = std::min(1.0, static_cast<double>(nd.ep_registered[e]) / nd.ep_assigned[e]);
                audit.min_live_exec_fraction = std::min(audit.min_live_exec_fraction, vx);
                v.rel = reliabilityUpdate(v.rel, false, vx, wr);
            }
        }
        for (size_t i = 0; i < domains.size(); ++i) {
            DE& de = *des[e][i];
            Domain& d = domains[i];
            const double v_rec = static_cast<double>(de.n_reg) / de.rep.size();
            const double ru = de.have_ru ? de.last_ru : 0.0;
            if (cfg.aflto) {
                AfltoStep st = afltoUpdate(d.aflto, v_rec, views[de.owner].rel, ru, ap);
                d.aflto.hist = st.hist_next;
                d.aflto.tau = st.tau_next;
                if (!thresholdsFeasible(d.aflto.tau.vec(), ap)) audit.infeasible_thresholds++;
            }
            a.sample("tau_v", d.aflto.tau.tau_v);
            a.sample("tau_r", d.aflto.tau.tau_r);
        }
        // I_W over available nodes.
        double mean_cpu = 0;
        for (double x : report_cpu_samples) mean_cpu += x;
        mean_cpu = report_cpu_samples.empty() ? 0.0 : mean_cpu / report_cpu_samples.size();
        std::vector<double> u;
        for (auto& nd : nodes) {
            if (!nd.ep_alive_end[e]) continue;
            const double w = nd.ep_admitted[e] / EPOCH_S;
            double c;
            if (nd.ep_admitted[e] > 0 && nd.ep_service[e] > 0) c = nd.ep_admitted[e] / nd.ep_service[e];
            else c = FOG_SPEED_SCALE * nd.speed / std::max(1e-9, mean_cpu / 1000.0);
            u.push_back(w / c);
        }
        if (!u.empty()) {
            double mu = 0;
            for (double x : u) mu += x;
            mu /= u.size();
            double var = 0;
            for (double x : u) var += (x - mu) * (x - mu);
            var /= u.size();
            a.sample("workload_imbalance", std::sqrt(var) / (mu + IW_EPSILON));
        }
        audit.activation_bound = activationBound(B_MAX, EPOCH_S, T_COOL_S, B_FAIL);
    }

    std::vector<EpochMetrics> run() {
        ModelScope scope(&ctx.cal.model);
        const OpCounts ops0 = threadOps();
        const double cpu0 = threadCpuMs();
        setup();
        while (!events.empty()) {
            Event ev = std::move(const_cast<Event&>(events.top()));
            events.pop();
            if (ev.t < now - 1e-12) throw std::logic_error("event scheduled in the past");
            now = ev.t;
            ev.fn();
        }
        for (int e = 0; e < cfg.num_epochs; ++e)
            if (finalized_count[e] != static_cast<int>(domains.size()))
                throw std::logic_error("epoch " + std::to_string(e) + " not finalized");
        // Generations every domain went through, read from the domains
        // themselves so any increment outside failover is counted.
        audit.generation_changes = 0;
        for (const Domain& d : domains) audit.generation_changes += d.gen_counter;
        audit.modeled_cpu_ms = ctx.cal.model.ms(threadOps() - ops0);
        audit.measured_cpu_ms = threadCpuMs() - cpu0;
        std::vector<EpochMetrics> out(cfg.num_epochs);
        static const char* kTotals[] = {"b_data", "b_coord", "b_rec", "b_del", "storage_bytes", "checkpoint_bytes",
                                        "checkpoint_cpu_ms", "fog_cpu_ms", "krm_cpu_ms", "cloud_cpu_ms",
                                        "sensor_cpu_ms", "migrations", "failovers", "micro_recoveries",
                                        "delegations_active", "delegations_standby", "included_reports",
                                        "instances_without_admission", "unregistered_slots"};
        for (int e = 0; e < cfg.num_epochs; ++e) {
            EpochAcc& a = acc[e];
            EpochMetrics& m = out[e];
            for (const char* k : kTotals) m.set(k, a.total.count(k) ? a.total.at(k) : 0.0);
            for (auto& [k, v] : a.total) m.set(k, v);
            for (auto& [k, p] : a.mean)
                if (p.second > 0) m.set(k, p.first / p.second);
            const double b = m.get("b_data") + m.get("b_coord") + m.get("b_rec");
            m.set("b_total", b);
            m.set("cpu_ms", m.get("fog_cpu_ms") + m.get("krm_cpu_ms") + m.get("cloud_cpu_ms"));
            if (m.get("included_reports") > 0) m.set("bytes_per_included_report", b / m.get("included_reports"));
        }
        return out;
    }
};

Simulation::Simulation(const RunConfig& cfg, const SharedContext& ctx, uint64_t seed)
    : impl_(std::make_unique<Impl>(cfg, ctx, seed, audit_)) {}
Simulation::~Simulation() = default;
std::vector<EpochMetrics> Simulation::run() { return impl_->run(); }
const std::vector<InstanceRecord>& Simulation::instances() const { return impl_->instances; }

// ---------------------------------------------------------------------------
// Calibration of the Phase III cost coefficients on a separate development
// trace (synthetic readings, not the evaluation dataset).
// ---------------------------------------------------------------------------
PartitionCosts calibrateCosts(const PaillierKeyPair& kp, const CostModel& model) {
    ModelScope scope(&model);
    PaillierOps ops(kp.pub());
    SigningKey node, cloud, krm;
    const int reps = 200;
    const int per_slot = 25;  // 1000 sensors x 2 reports / 10 domains / m=8
    auto median = [](std::vector<double> v) {
        std::sort(v.begin(), v.end());
        return v[v.size() / 2];
    };
    Bytes key = randomBytes(32), auth = randomBytes(32);
    std::vector<double> rec, sign, stor;
    size_t env_bytes = 0, cp_bytes = 0;
    for (int r = 0; r < reps; ++r) {
        // Per-report transformation (HMAC, AEAD decrypt, Paillier, inclusion).
        Bytes aad;
        putU32(aad, 1);
        putU64(aad, static_cast<uint64_t>(r));
        auto nonce = makeNonce(7, static_cast<uint64_t>(r) + 1);
        Bytes pt;
        putU32(pt, static_cast<uint32_t>(1000 + r));
        Bytes ct = aeadEncrypt(key, nonce, aad, pt);
        Bytes mac_in = aad;
        mac_in.insert(mac_in.end(), nonce.begin(), nonce.end());
        mac_in.insert(mac_in.end(), ct.begin(), ct.end());
        auto tag = hmacSha256(auth, mac_in);
        env_bytes = aad.size() + nonce.size() + ct.size() + tag.size();
        BnPtr acc = ops.identity();
        CpuTimer t;
        auto tag2 = hmacSha256(auth, mac_in);
        Bytes out;
        const bool ok = constantTimeEqual(tag.data(), tag2.data(), kHmacBytes) &&
                        aeadDecrypt(key, nonce, aad, ct, out);
        BnPtr c = ops.encrypt(1000 + static_cast<uint64_t>(r));
        ops.mulInto(acc.get(), c.get());
        rec.push_back(t.ms());
        if (!ok) throw std::runtime_error("calibration: report authentication failed");
        // Checkpoint construction and signature.
        CpuTimer t2;
        Bytes cp;
        for (int x = 0; x < 6; ++x) putU32(cp, static_cast<uint32_t>(x));
        putBn(cp, acc.get(), ops.pub().ciphertextBytes());
        for (int x = 0; x < per_slot; ++x) {
            putU64(cp, static_cast<uint64_t>(x));
            putU32(cp, 0);
            putU32(cp, static_cast<uint32_t>(x));
        }
        Bytes h(32, 0);
        cp.insert(cp.end(), h.begin(), h.end());
        Bytes sig = node.sign(cp);
        sign.push_back(t2.ms());
        cp_bytes = cp.size() + sig.size();
        // Storage receipt and KRM verification.
        CpuTimer t3;
        auto dig = sha256(cp);
        Bytes rc(dig.begin(), dig.end());
        Bytes rsig = cloud.sign(rc);
        const bool v1 = verifySignature(node.pkey(), cp, sig);
        const bool v2 = verifySignature(cloud.pkey(), rc, rsig);
        stor.push_back(t3.ms());
        if (!v1 || !v2) throw std::runtime_error("calibration: signature check failed");
    }
    PartitionCosts c;
    c.beta_p = median(sign) / FOG_SPEED_SCALE;
    c.beta_c = (NET_FOG_CLOUD_S + cp_bytes / LINK_BYTES_PER_S) * 1000.0;
    c.beta_s = median(stor) + NET_KRM_S * 1000.0;
    c.beta_rec = median(rec) / FOG_SPEED_SCALE + (NET_SENSOR_FOG_S + env_bytes / LINK_BYTES_PER_S) * 1000.0;
    c.c0 = C0;
    if (!(c.beta_p > 0 && c.beta_c >= 0 && c.beta_s >= 0 && c.beta_rec > 0))
        throw std::logic_error("calibrated costs violate beta_p > 0, beta_rec > 0");
    return c;
}

namespace {
uint64_t fixed9(double x) { return static_cast<uint64_t>(std::llround(x * 1e9)); }
uint64_t micros(double t) { return static_cast<uint64_t>(t * 1e6); }
}  // namespace

Bytes dspMessage(const DspFields& f) {
    Bytes b = {'D', 'S', 'P'};
    putU32(b, f.i);
    putU32(b, f.e);
    putU32(b, f.g);
    b.insert(b.end(), f.h.begin(), f.h.end());
    putU32(b, f.m);
    for (uint32_t v : f.versions) putU32(b, v);
    for (double x : {f.cap, f.fe, f.risk}) putU64(b, fixed9(x));
    putU64(b, micros(f.t_exp));
    return b;
}

Bytes delegationCredential(const DelegationFields& f) {
    Bytes b = {'D', 'E', 'L'};
    putU32(b, f.i);
    putU32(b, f.cand);
    putU32(b, f.e);
    putU32(b, f.g);
    putU32(b, f.kv);
    for (uint32_t k : f.slots) putU32(b, k);
    putU64(b, micros(f.t_exp));
    return b;
}

Bytes fsmMessage(const FsmFields& f) {
    Bytes b = {'F', 'S', 'M'};
    putU32(b, f.i);
    putU32(b, f.e);
    putU32(b, f.g);
    b.insert(b.end(), f.h.begin(), f.h.end());
    for (const auto& r : f.refs) {
        putU32(b, r.k);
        putU32(b, r.version);
        b.insert(b.end(), r.digest.begin(), r.digest.end());
    }
    return b;
}

bool checkFsm(const Bytes& fsm, const Bytes& sig, EVP_PKEY* krm_pub, uint32_t i, uint32_t e, uint32_t g_cur) {
    if (!verifySignature(krm_pub, fsm, sig)) return false;
    return getU32(fsm, kFsmDomainOff) == i && getU32(fsm, kFsmEpochOff) == e && getU32(fsm, kFsmGenOff) == g_cur;
}

Bytes commitmentMessage(const CommitFields& f) {
    Bytes b = {'C', 'M', 'T'};
    putU32(b, f.i);
    putU32(b, f.e);
    putU32(b, f.g);
    putU32(b, f.owner);
    b.insert(b.end(), f.h.begin(), f.h.end());
    b.insert(b.end(), f.C.begin(), f.C.end());
    putU64(b, f.n_r);
    b.insert(b.end(), f.r_digest.begin(), f.r_digest.end());
    putU64(b, fixed9(f.v_rec));
    putU32(b, f.mode);
    putU64(b, fixed9(f.rel));
    putU32(b, f.complete ? 1u : 0u);
    return b;
}

CredCheck checkCredential(const Bytes& msg, const Bytes& sig, EVP_PKEY* krm_pub, size_t recipient_off,
                          size_t gen_off, uint32_t recipient, uint32_t g_cur, double now) {
    if (msg.size() < 8 || !verifySignature(krm_pub, msg, sig)) return CredCheck::BadSignature;
    if (getU32(msg, recipient_off) != recipient) return CredCheck::WrongRecipient;
    if (getU32(msg, gen_off) != g_cur) return CredCheck::StaleGeneration;
    if (!(now * 1e6 < static_cast<double>(getU64(msg, msg.size() - 8)))) return CredCheck::Expired;
    return CredCheck::Ok;
}

CommitCheck checkCommitment(const Bytes& cm, const Bytes& sig, EVP_PKEY* krm_pub, uint32_t g_final,
                            std::set<std::pair<uint32_t, uint32_t>>& accepted) {
    if (!verifySignature(krm_pub, cm, sig)) return CommitCheck::BadSignature;
    if (getU32(cm, kCmtGenOff) != g_final) return CommitCheck::StaleGeneration;
    if (!accepted.insert({getU32(cm, kCmtDomainOff), getU32(cm, kCmtEpochOff)}).second) return CommitCheck::Duplicate;
    return CommitCheck::Ok;
}

}  // namespace plosha

namespace plosha {
namespace {
std::string utcNow() {
    char buf[32];
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    gmtime_r(&t, &tm);
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}
std::string hostName() {
    char buf[256] = {0};
    if (gethostname(buf, sizeof buf - 1) != 0) return "unknown";
    return buf;
}
}  // namespace

Calibration calibrate(const PaillierKeyPair& kp, int load_threads) {
    if (load_threads < 1) throw std::invalid_argument("calibration needs at least one thread");
    // Every thread measures the primitives at the same time; each cost is the
    // median over threads, so the model reflects CPU cost under the load
    // the experiments run at (one process, load_threads worker threads).
    std::vector<Calibration> per(static_cast<size_t>(load_threads));
    std::vector<std::string> errs(per.size());
    std::vector<std::thread> pool;
    for (size_t t = 0; t < per.size(); ++t)
        pool.emplace_back([&, t]() {
            try {
                per[t].model = measureCostModel(kp);
            } catch (const std::exception& ex) {
                errs[t] = ex.what();
            }
        });
    for (auto& th : pool) th.join();
    for (const auto& e : errs)
        if (!e.empty()) throw std::runtime_error("calibration thread failed: " + e);
    auto med = [&](auto get) {
        std::vector<double> v;
        for (const auto& c : per) v.push_back(get(c));
        std::sort(v.begin(), v.end());
        const size_t n = v.size();
        return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
    };
    Calibration c;
    for (int i = 0; i < kOpCount; ++i) {
        c.model.call_ms[i] = med([i](const Calibration& x) { return x.model.call_ms[i]; });
        c.model.byte_ms[i] = med([i](const Calibration& x) { return x.model.byte_ms[i]; });
    }
    if (!c.model.valid()) throw std::runtime_error("calibration produced an invalid cost model");
    c.costs = calibrateCosts(kp, c.model);  // deterministic function of the model
    c.paillier_bits = kp.pub().bits();
    c.load_threads = load_threads;
    c.created_utc = utcNow();
    c.host = hostName();
    return c;
}

void writeCalibration(const Calibration& c, const std::string& path) {
    std::ofstream f(path);
    if (!f) throw std::runtime_error("cannot write calibration " + path);
    f.precision(17);
    f << "# PLOSHA-RMFR calibration (fixed before test evaluation; tex 3922-3926)\n";
    f << "format 1\n";
    f << "created_utc " << c.created_utc << "\n";
    f << "host " << c.host << "\n";
    f << "paillier_bits " << c.paillier_bits << "\n";
    f << "load_threads " << c.load_threads << "\n";
    for (int i = 0; i < kOpCount; ++i) {
        f << "call_ms." << opName(i) << " " << c.model.call_ms[i] << "\n";
        f << "byte_ms." << opName(i) << " " << c.model.byte_ms[i] << "\n";
    }
    f << "beta_p " << c.costs.beta_p << "\n";
    f << "beta_c " << c.costs.beta_c << "\n";
    f << "beta_s " << c.costs.beta_s << "\n";
    f << "beta_rec " << c.costs.beta_rec << "\n";
    f << "c0 " << c.costs.c0 << "\n";
    if (!f) throw std::runtime_error("cannot write calibration " + path);
}

Calibration readCalibration(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("cannot open calibration " + path);
    std::map<std::string, std::string> kv;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        const size_t sp = line.find(' ');
        if (sp == std::string::npos) throw std::runtime_error("calibration: malformed line: " + line);
        if (!kv.emplace(line.substr(0, sp), line.substr(sp + 1)).second)
            throw std::runtime_error("calibration: duplicate key " + line.substr(0, sp));
    }
    auto need = [&](const std::string& k) -> const std::string& {
        auto it = kv.find(k);
        if (it == kv.end()) throw std::runtime_error("calibration: missing " + k);
        return it->second;
    };
    auto num = [&](const std::string& k) {
        size_t used = 0;
        const double v = std::stod(need(k), &used);
        if (used != need(k).size() || !std::isfinite(v)) throw std::runtime_error("calibration: bad " + k);
        return v;
    };
    if (need("format") != "1") throw std::runtime_error("calibration: unsupported format");
    Calibration c;
    c.created_utc = need("created_utc");
    c.host = need("host");
    c.paillier_bits = static_cast<int>(num("paillier_bits"));
    {
        const double lt = num("load_threads");
        if (!(lt >= 1 && lt == std::floor(lt) && lt <= 4096)) throw std::runtime_error("calibration: bad load_threads");
        c.load_threads = static_cast<int>(lt);
    }
    for (int i = 0; i < kOpCount; ++i) {
        c.model.call_ms[i] = num(std::string("call_ms.") + opName(i));
        c.model.byte_ms[i] = num(std::string("byte_ms.") + opName(i));
    }
    c.costs.beta_p = num("beta_p");
    c.costs.beta_c = num("beta_c");
    c.costs.beta_s = num("beta_s");
    c.costs.beta_rec = num("beta_rec");
    c.costs.c0 = num("c0");
    if (!c.model.valid()) throw std::runtime_error("calibration: invalid cost model");
    if (!(c.costs.beta_p > 0 && c.costs.beta_c >= 0 && c.costs.beta_s >= 0 && c.costs.beta_rec > 0 &&
          c.costs.c0 > 0 && c.costs.c0 <= 1))
        throw std::runtime_error("calibration: beta coefficients out of range");
    if (c.paillier_bits != PAILLIER_KEY_BITS)
        throw std::runtime_error("calibration: made for " + std::to_string(c.paillier_bits) +
                                 "-bit Paillier, prototype uses " + std::to_string(PAILLIER_KEY_BITS));
    return c;
}

}  // namespace plosha
