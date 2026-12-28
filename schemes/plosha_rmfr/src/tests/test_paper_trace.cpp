// T14: independent traceability checks of the code against
// References/PLOSHA-RMFR.tex. Every assertion message starts with the id of
// its row in docs/evidence/traceability.tsv; verify_traceability.py requires
// each referenced message to appear as "pass: <message>" in the test log.
//
// Two kinds of assertions:
//   [X-..]            the code does what the tex says (a MATCH row)
//   [X-..] MISMATCH:  the code deviates from the tex in the stated way (a
//                     MISMATCH row). If the code is later changed to follow
//                     the tex, the witness fails and the row must be updated,
//                     so a mismatch cannot silently disappear or linger.
//
// Expected values are derived from the tex formulas here, not by calling the
// function under test with the same inputs.

#include "../config.hpp"
#include "../crypto.hpp"
#include "../engine.hpp"
#include "../experiments.hpp"
#include "../metrics.hpp"
#include "../phases.hpp"
#include "assert.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <map>
#include <random>
#include <regex>
#include <fstream>
#include <sstream>
#include <vector>
#include <cctype>
#include <set>
#include <string>

using namespace plosha;

namespace {
const char* kDataset = "../../../../dataset/plosha_dataset.csv";

struct Result {
    std::vector<EpochMetrics> ep;
    RunAudit audit;
    std::vector<InstanceRecord> inst;
};

Result run(const RunConfig& c, const SharedContext& ctx, uint64_t seed = 3) {
    Simulation s(c, ctx, seed);
    Result r;
    r.ep = s.run();
    r.audit = s.audit();
    r.inst = s.instances();
    return r;
}

RunConfig small(int epochs = 3) {
    RunConfig c;
    c.num_sensors = 500;
    c.num_fog_nodes = 5;
    c.num_epochs = epochs;
    c.dataset_path = kDataset;
    return c;
}

bool hasMetric(const std::vector<std::string>& v, const std::string& m) {
    return std::find(v.begin(), v.end(), m) != v.end();
}

std::string label(const SweepPoint& p, const std::string& k) {
    for (auto& l : p.labels)
        if (l.first == k) return l.second;
    return "";
}
}  // namespace

static std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

int main() {
    PaillierKeyPair kp(PAILLIER_KEY_BITS, 256, 16);
    Dataset ds(kDataset);
    // Fixed reference calibration (as in test_engine's scenario sections), so
    // simulated timing and the outcome do not depend on the test machine.
    const char* cal_env = std::getenv("PLOSHA_TEST_CALIBRATION");
    const Calibration cal = readCalibration(cal_env ? cal_env : "reference_calibration.txt");
    SharedContext ctx{kp, ds, cal};
    std::mt19937_64 rng(20261211);

    // ------------------------------------------------------------------
    TEST_SECTION("Phase I: nonce, sensor authentication, Paillier setup");
    {
        // eq:nonce-construction: 96-bit nonce = 32-bit prefix || 64-bit counter.
        const auto n = makeNonce(0x01020304u, 0x0A0B0C0D0E0F1011ULL);
        ASSERT_EQ(n.size(), static_cast<size_t>(12), "[P1-NONCE] nonce is 96 bits");
        const std::array<uint8_t, 12> want = {1, 2, 3, 4, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11};
        ASSERT(n == want, "[P1-NONCE] nonce = 32-bit prefix || 64-bit counter");
        ASSERT(makeNonce(7, 1) != makeNonce(7, 2), "[P1-NONCE] distinct counters give distinct nonces");
        ASSERT(makeNonce(7, 1) != makeNonce(8, 1), "[P1-NONCE] distinct sensor prefixes give distinct nonces");

        // eq:sensor-authentication: tag over a || nu || CT verifies only with k_auth.
        const Bytes k = randomBytes(32), kauth = randomBytes(32), kother = randomBytes(32);
        Bytes a;
        putU32(a, 3);
        putU64(a, 42);
        Bytes pt;
        putU32(pt, 1234);
        const Bytes ct = aeadEncrypt(k, n, a, pt);
        Bytes in = a;
        in.insert(in.end(), n.begin(), n.end());
        in.insert(in.end(), ct.begin(), ct.end());
        const auto tag = hmacSha256(kauth, in);
        const auto tag2 = hmacSha256(kother, in);
        ASSERT(!constantTimeEqual(tag.data(), tag2.data(), kHmacBytes),
               "[P1-HMAC] another sensor's key cannot produce the tag (no cross-sensor impersonation)");
        // AEAD binds a_rid: a different context fails authentication.
        Bytes a2 = a;
        a2[0] ^= 1;
        Bytes out;
        ASSERT(!aeadDecrypt(k, n, a2, ct, out), "[P3-AEAD] AEAD.Dec rejects a changed a_rid");
        ASSERT(aeadDecrypt(k, n, a, ct, out) && out == pt, "[P3-AEAD] AEAD.Dec recovers d_rid under the right context");

        // eq:plaintext-range / eq:overflow-bound: the largest |E_{i,e}| of any
        // configured Exp1-6 point times d_max stays below n_P.
        CliOptions full;
        int64_t max_e = 0;
        for (int e = 1; e <= 6; ++e)
            for (auto& p : experimentPoints(e, full)) {
                const int64_t per_domain = static_cast<int64_t>(p.cfg.num_sensors / p.cfg.num_fog_nodes);
                double r = p.cfg.reports_per_sensor;
                if (p.cfg.burst_from_epoch >= 0) r *= p.cfg.burst_multiplier;
                max_e = std::max<int64_t>(max_e, per_domain * static_cast<int64_t>(std::llround(r)));
            }
        ASSERT_EQ(max_e, 300, "[P1-RANGE] largest |E_i,e| over all Exp1-6 points is 300");
        BnPtr bound = bnNew();
        BN_set_word(bound.get(), static_cast<BN_ULONG>(max_e) * D_MAX);
        ASSERT(BN_cmp(bound.get(), kp.pub().n()) < 0, "[P1-RANGE] |E_i,e| d_max < n_P holds for every configured point");
        ASSERT_EQ(kp.pub().bits(), 2048, "[P1-PAILLIER] Paillier modulus n_P has 2048 bits");

        // C_micro = 1 is the multiplicative identity (Phase III Step 4 init).
        PaillierOps ops(kp.pub());
        BnPtr id = ops.identity();
        ASSERT(BN_is_one(id.get()), "[P3-INIT] C_micro,k initialised to 1");
        ASSERT_EQ(kp.decrypt(id.get()), 0u, "[P3-INIT] Dec(1) = 0 (empty coverage)");
    }

    // ------------------------------------------------------------------
    TEST_SECTION("Phase III: homomorphic aggregation identities (tex 1333-1453)");
    {
        PaillierOps ops(kp.pub());
        std::uniform_int_distribution<uint32_t> ud(0, D_MAX);
        // m* micro-slots, each C_micro,k = prod C_rid; C_agg = prod C_micro,k.
        const int m = 5;
        BnPtr agg = ops.identity();
        uint64_t total = 0;
        bool slot_ok = true;
        for (int k = 0; k < m; ++k) {
            BnPtr micro = ops.identity();
            uint64_t s = 0;
            for (int j = 0; j < 20; ++j) {
                const uint32_t d = ud(rng);
                BnPtr c = ops.encrypt(d);
                ops.mulInto(micro.get(), c.get());
                s += d;
            }
            slot_ok &= kp.decrypt(micro.get()) == s;
            ops.mulInto(agg.get(), micro.get());
            total += s;
        }
        ASSERT(slot_ok, "[P3-MICRO] Dec(C_micro,k) = sum of d_rid over R_i,e,k for every slot");
        ASSERT_EQ(kp.decrypt(agg.get()), total, "[P3-AGG] Dec(C_agg,i) = sum of d_rid over R_i,e");
        // Selective recovery: C^rec = C_micro * prod_{B} C_rid adds exactly B.
        BnPtr cp = ops.encrypt(100);
        const uint64_t before = kp.decrypt(cp.get());
        BnPtr b1 = ops.encrypt(7), b2 = ops.encrypt(9);
        ops.mulInto(cp.get(), b1.get());
        ops.mulInto(cp.get(), b2.get());
        ASSERT_EQ(kp.decrypt(cp.get()), before + 16, "[P4-SEL] C_micro^rec = C_micro prod_B C_rid decrypts to old sum + B");
        // Two encryptions of the same value differ (fresh BPV blinding).
        BnPtr x1 = ops.encrypt(5), x2 = ops.encrypt(5);
        ASSERT(BN_cmp(x1.get(), x2.get()) != 0, "[P1-PAILLIER] Enc is randomized (fresh blinding per report)");
    }

    // ------------------------------------------------------------------
    TEST_SECTION("Phase III Step 1: partitioning identities (tex 1137-1176)");
    {
        std::uniform_real_distribution<double> ua(0.01, 50), ub(0.001, 5000);
        int bad_cond = 0, bad_diff = 0, bad_convex = 0, bad_bracket = 0;
        for (int t = 0; t < 20000; ++t) {
            const double a = ua(rng), b = ub(rng);
            for (int m = 1; m < 20; ++m) {
                const double d = partitionObjective(m + 1, a, b) - partitionObjective(m, a, b);
                if (std::fabs(d - (a - b / (m * (m + 1.0)))) > 1e-9 * (1 + std::fabs(d))) bad_diff++;
                // eq:partition-condition: moving to m+1 strictly helps iff b > a m (m+1)
                if ((d < 0) != (b > a * m * (m + 1.0))) {
                    if (std::fabs(b - a * m * (m + 1.0)) > 1e-9 * b) bad_cond++;
                }
                // J''(m) = 2b/m^3 > 0: discrete convexity
                const double second = partitionObjective(m + 2, a, b) - 2 * partitionObjective(m + 1, a, b) +
                                      partitionObjective(m, a, b);
                if (second < -1e-9) bad_convex++;
            }
            // m* in {floor(m_bar), ceil(m_bar)}, m_bar = min{m_max, max{1, sqrt(b/a)}}
            const double mbar = std::min(16.0, std::max(1.0, std::sqrt(b / a)));
            const int ms = optimalSlots(a, b, 16);
            if (ms != static_cast<int>(std::floor(mbar)) && ms != static_cast<int>(std::ceil(mbar))) bad_bracket++;
        }
        ASSERT_EQ(bad_diff, 0, "[P3-JDIFF] J(m+1) - J(m) = a - b/(m(m+1)) on 20000 random (a, b)");
        ASSERT_EQ(bad_cond, 0, "[P3-COND] J(m+1) < J(m) exactly when b > a m (m+1)");
        ASSERT_EQ(bad_convex, 0, "[P3-CONVEX] J is convex in m (J'' = 2b/m^3 > 0)");
        ASSERT_EQ(bad_bracket, 0, "[P3-MBAR] m* is floor or ceil of m_bar = min{m_max, max{1, sqrt(b/a)}}");
    }

    // ------------------------------------------------------------------
    TEST_SECTION("Phase V: AFLTO bounded adaptation (Theorem aflto, tex 3344-3353)");
    {
        AfltoParams p = afltoParams();
        std::uniform_real_distribution<double> u01(0, 1);
        double mu2 = 0;
        for (double m : p.mu) mu2 += m * m;
        const double mu_norm = std::sqrt(mu2);
        int bad = 0, infeasible = 0, bad_unit = 0;
        AfltoState s;
        s.tau = initialThresholds();
        for (int t = 0; t < 20000; ++t) {
            const double v = u01(rng), rel = u01(rng), ru = u01(rng);
            AfltoStep st = afltoUpdate(s, v, rel, ru, p);
            double d2 = 0;
            const auto a = s.tau.vec(), b = st.tau_next.vec();
            for (int i = 0; i < 6; ++i) d2 += (b[i] - a[i]) * (b[i] - a[i]);
            if (std::sqrt(d2) > std::fabs(st.error_db) * mu_norm + 1e-12) bad++;
            if (std::fabs(st.error_db) > 1.0 + 1e-12) bad_unit++;
            if (!thresholdsFeasible(b, p)) infeasible++;
            s.hist = st.hist_next;
            s.tau = st.tau_next;
        }
        ASSERT_EQ(bad, 0, "[P5-BOUND] ||tau(t+1) - tau(t)|| <= |e~(t)| ||mu|| over 20000 closed-loop steps");
        ASSERT_EQ(bad_unit, 0, "[P5-BOUND] |e~(t)| <= 1, so the step is at most ||mu||");
        ASSERT_EQ(infeasible, 0, "[P5-FEAS] tau(t) stays in T for every step");
        // tau_1 + delta <= tau_2, tau_2 + delta <= tau_3 strictly ordered (tex 1646, 2205-2206)
        const auto t0 = initialThresholds();
        ASSERT(t0.tau_1 < t0.tau_2 && t0.tau_2 < t0.tau_3, "[P4-MODE] initial 0 <= tau_1 < tau_2 < tau_3 <= 1");
    }

    // ------------------------------------------------------------------
    TEST_SECTION("Engine: failure-free run, invariants and metric formulas");
    {
        RunConfig c = small(3);
        Result r = run(c, ctx);
        bool vok = true, btot = true;
        for (auto& e : r.ep) {
            vok &= e.get("v_rec") >= 0.0 && e.get("v_rec") <= 1.0;
            btot &= e.get("b_total") == e.get("b_data") + e.get("b_coord") + e.get("b_rec");
        }
        ASSERT(vok, "[P3-VBOUND] 0 <= V_i <= 1 in every epoch");
        ASSERT(btot, "[EXP5-BTOTAL] B_total = B_data + B_coord + B_rec in every epoch");
        bool jok = true;
        for (auto& i : r.inst) jok &= i.j_obs == i.c_cp + i.risk * i.c_rec;
        ASSERT(!r.inst.empty() && jok, "[EXP4-JOBS] J_obs(m) = C_cp(m) + Risk C_rec(m) for every instance");
        // |delta_k| = Delta / m*: every instance's m within [1, 16].
        bool mok = true;
        for (auto& i : r.inst) mok &= i.m >= 1 && i.m <= M_MAX;
        ASSERT(mok, "[P3-PARTITION] adaptive m* within [1, m_max] for every instance");
        ASSERT_EQ(r.audit.reports_admitted, r.audit.reports_expected, "[P3-VALID] every authentic report admitted exactly once");
        ASSERT_EQ(r.audit.auth_failures + r.audit.range_rejections, 0, "[P3-VALID] no authentic in-range report rejected");
        ASSERT_EQ(r.audit.stale_checkpoints_rejected, 0, "[P3-CPADM] no checkpoint rejected without failures");
        // Each registered checkpoint carries s = s_cur + 1; with no rejections
        // every closed slot registers at least once.
        ASSERT(r.audit.checkpoints_registered >= r.audit.domain_epochs, "[P3-CPADM] at least one checkpoint registered per domain-epoch");
        // A_complete = 1 and E_sum = 0 under full coverage.
        double ac = 0;
        for (auto& e : r.ep) ac += e.get("a_complete");
        ASSERT_EQ(ac / r.ep.size(), 1.0, "[EXP6-ACOMP] A_complete = 1 without failures or disruptions");
        ASSERT_EQ(r.audit.sum_checks_complete, r.audit.domain_epochs, "[EXP6-ESUM] E_sum evaluated under full coverage for every domain-epoch");
        // Checkpoint size |CP| = |CT_P| + |Sig| + |Meta| + |R||rid| (tex 3714-3719).
        // Meta = (i,e,k,g,v,s) 24 B + |R| count 4 B + h 32 B; rid = 16 B; CT_P = |n^2| bytes.
        const double ctp = static_cast<double>(kp.pub().ciphertextBytes());
        double cp_bytes = 0;
        for (auto& e : r.ep) cp_bytes += e.get("checkpoint_bytes");
        const double fixed_part = r.audit.checkpoints_registered * (ctp + kSigBytes + 24 + 4 + 32);
        const double rid_part = cp_bytes - fixed_part;
        ASSERT(rid_part >= 16.0 * r.audit.reports_expected - 1e-6 && std::fmod(rid_part, 16.0) == 0.0,
               "[COMM-CP] checkpoint bytes = K_reg (|CT_P| + |Sig| + |Meta|) + 16 B per covered rid");
    }

    // ------------------------------------------------------------------
    TEST_SECTION("Engine: node outage, loss bound and reconstruction identities");
    {
        // Theorem recovery (eq:loss-bound): reports needing reconstruction are
        // confined to affected micro-slots. With fixed m = 8 an outage affects
        // at most the open slot and the slot inside its checkpoint grace
        // period, so N_rec <= 2 |E| / m.
        for (double f : {0.25, 0.5, 0.75}) {
            RunConfig c = small(3);
            c.slot_policy = SlotPolicy::Fixed;
            c.fixed_m = 8;
            c.failures_per_epoch = 1;
            c.failure_fraction = f;
            Result r = run(c, ctx);
            const double E = 500.0 / 5 * REPORTS_PER_SENSOR;
            double worst = 0;
            for (auto& e : r.ep)
                if (e.has("n_rec")) worst = std::max(worst, e.get("n_rec"));
            ASSERT(worst <= 2.0 * E / 8 + 1e-9, "[SEC-LOSS] N_rec <= a |E|/m* with a = 2 affected slots (crash at " << f << ")");
        }
        // eq:relative-reconstruction: N_rec^B - N_rec = N_cp - N_cp^B for a
        // baseline B without DMC on the matched trace (same N_due).
        RunConfig a = small(3), b = small(3);
        a.slot_policy = b.slot_policy = SlotPolicy::Fixed;
        a.fixed_m = b.fixed_m = 8;
        a.failures_per_epoch = b.failures_per_epoch = 1;
        b.dmc = false;
        Result ra = run(a, ctx), rb = run(b, ctx);
        double due_a = 0, due_b = 0, cp_a = 0, cp_b = 0, rec_a = 0, rec_b = 0;
        for (auto& e : ra.ep) { due_a += e.get("n_due"); cp_a += e.get("n_cp"); rec_a += e.get("n_rec"); }
        for (auto& e : rb.ep) { due_b += e.get("n_due"); cp_b += e.get("n_cp"); rec_b += e.get("n_rec"); }
        ASSERT_EQ(due_a, due_b, "[SEC-RELREC] matched trace: same N_due with and without DMC");
        ASSERT_NEAR(rec_b - rec_a, cp_a - cp_b, 1e-9, "[SEC-RELREC] N_rec^B - N_rec = N_cp - N_cp^B");
        ASSERT(cp_a > cp_b, "[SEC-RELREC] DMC preserves more due contributions than no DMC");
        // Ownership fencing: every owner outage that ends in failover is fenced
        // under a new generation; no stale generation is registered.
        ASSERT_EQ(ra.audit.gen_violations, 0, "[P4-FENCE] no checkpoint registered under a stale generation");
        ASSERT(ra.audit.failovers >= 3, "[P4-FAILOVER] each injected outage leads to a failover");
        ASSERT_EQ(ra.audit.nonzero_sum_errors, 0, "[SEC-RECCORR] Dec(C_agg^rec) = sum over R^rec after failover");
    }

    // ------------------------------------------------------------------
    TEST_SECTION("Experiment configuration details");
    {
        CliOptions full;
        // Exp4 conditions (tex 4250-4253): stable, burst, elevated risk, reduced capacity, overload+failure.
        std::set<std::string> conds;
        for (auto& p : experimentPoints(4, full)) conds.insert(label(p, "condition"));
        ASSERT(conds == std::set<std::string>({"stable", "burst", "elevated_risk", "reduced_capacity", "overload_failure"}),
               "[EXP4-CONDS] Exp4 evaluates the five operating conditions of the tex");
        // Exp4 records Cap, Risk, a, b, m* (tex 4257-4259) and selection latency.
        auto r4 = experimentResults(4)[0].metrics;
        bool rec4 = true;
        for (auto m : {"plan_cap", "plan_risk", "plan_a", "plan_b", "m_selected", "selection_latency_ms", "j_obs"})
            rec4 &= hasMetric(r4, m);
        ASSERT(rec4, "[EXP4-RECORD] Exp4 records Cap, Risk, a, b, m*, J_obs and selection latency");
        // Exp2 measures (tex 4093-4098).
        auto r2 = experimentResults(2)[0].metrics;
        bool rec2 = true;
        for (auto m : {"workload_imbalance", "scheduling_latency_ms", "queue_occupancy", "migrations", "deadline_miss_ratio"})
            rec2 &= hasMetric(r2, m);
        ASSERT(rec2, "[EXP2-METRICS] Exp2 records I_W, scheduling latency, queue occupancy, migrations, deadline-miss ratio");
        // Inference cost is scheduling overhead and baseline training cost is
        // reported separately (tex 4095-4098).
        ASSERT(hasMetric(r2, "training_cpu_ms") && hasMetric(r2, "scheduler_cpu_ms"),
               "[EXP2-TRAIN] Exp2 results report inference CPU (scheduler_cpu_ms) and training CPU (training_cpu_ms)");
        RunConfig c22 = small(2);
        c22.scheduler = Scheduler::Ref22;
        Result r22 = run(c22, ctx);
        RunConfig cpl = small(2);
        Result rpl = run(cpl, ctx);
        auto total = [](const Result& r, const char* k) {
            double s = 0;
            for (auto& e : r.ep)
                if (e.has(k)) s += e.get(k);
            return s;
        };
        auto present = [](const Result& r, const char* k) {
            bool all = !r.ep.empty();
            for (auto& e : r.ep) all &= e.has(k);
            return all;
        };
        const double train = total(r22, "training_cpu_ms");
        ASSERT(train > 0 && present(r22, "scheduler_cpu_ms") && total(r22, "scheduler_cpu_ms") > 0,
               "[EXP2-TRAIN] Ref22 reports its training CPU (" << train << " ms) and inference CPU");
        ASSERT(present(rpl, "training_cpu_ms") && total(rpl, "training_cpu_ms") == 0.0 && total(rpl, "scheduler_cpu_ms") > 0,
               "[EXP2-TRAIN] PLOSHA has no training cost and reports its inference CPU");
        ASSERT_EQ(r22.audit.sched_latency_below_cpu + rpl.audit.sched_latency_below_cpu, 0,
                  "[EXP2-TRAIN] every decision's CPU time is charged to the simulated clock");
        // Exp3 records the latency breakdown (tex 4174-4177) and success separately (4185-4187).
        auto r3 = experimentResults(3)[0].metrics;
        bool rec3 = true;
        for (auto m : {"detection_latency_ms", "ownership_latency_ms", "key_provisioning_latency_ms", "restore_latency_ms",
                       "reconstruction_latency_ms", "recovery_latency_ms", "recovery_deadline_miss", "n_rec", "n_rec_success"})
            rec3 &= hasMetric(r3, m);
        ASSERT(rec3, "[EXP3-METRICS] Exp3 records detection, ownership, key, restore, reconstruction, end-to-end latency, misses, N_rec and successes");
        // Exp5 (tex 4336-4361).
        auto r5 = experimentResults(5)[0].metrics;
        bool rec5 = true;
        for (auto m : {"b_data", "b_coord", "b_rec", "b_total", "storage_bytes", "registration_latency_ms", "krm_cpu_ms",
                       "bytes_per_included_report"})
            rec5 &= hasMetric(r5, m);
        ASSERT(rec5, "[EXP5-METRICS] Exp5 records B_data, B_coord, B_rec, B_total, storage, registration latency, KRM CPU, bytes per report");
        // Exp6 (tex 4407-4468): complete, accepted/rejected partial per tau_app, uncommitted.
        auto r6 = experimentResults(6)[0].metrics;
        bool rec6 = true;
        for (auto m : {"v_rec", "e_sum", "a_complete", "a_service_090", "a_service_095", "a_service_100", "frac_complete",
                       "frac_partial_accepted_090", "frac_partial_rejected_090", "frac_uncommitted"})
            rec6 &= hasMetric(r6, m);
        ASSERT(rec6, "[EXP6-METRICS] Exp6 records V_rec, E_sum, A_complete, A_service for tau_app 0.90/0.95/1.00 and outcome fractions");
        // Exp1 (tex 3993-4008).
        auto r1b = experimentResults(1)[1].metrics;
        bool rec1 = true;
        for (auto m : {"aggregation_latency_ms", "cpu_ms", "checkpoint_cpu_ms", "checkpoint_bytes", "g_reuse", "n_due", "n_cp", "n_rec"})
            rec1 &= hasMetric(r1b, m);
        ASSERT(rec1, "[EXP1-METRICS] Exp1 records latency, CPU, checkpoint overhead, G_reuse and reconstruction workload");
        // Exp2 degradation and Exp6 disruption values that the tex does not fix.
        for (auto& p : experimentPoints(2, full))
            if (p.cfg.degrade_speed_multiplier != 0.25) rec2 = false;
        ASSERT(rec2, "[EXP2-DEGRADE] Exp2 degraded nodes run at 0.25 x speed (Table tab:experimental-parameters)");
        bool d6 = true;
        for (auto& p : experimentPoints(6, full)) d6 &= p.cfg.disruption_fraction == EXP6_DISRUPTION_PROB;
        ASSERT(d6 && EXP6_DISRUPTION_PROB == 0.001, "[EXP6-DISRUPT] Exp6 disruption probability 0.001 per report (Table tab:experimental-parameters)");
        // Exp3 Ref22 excluded from recovery comparisons (tex 4149-4150).
        bool no22 = true;
        for (int e : {3, 5, 6})
            for (auto& p : experimentPoints(e, full)) no22 &= p.cfg.scheduler != Scheduler::Ref22 && label(p, "variant").find("ref22") == std::string::npos;
        ASSERT(no22, "[EXP3-REF22] Ref22 is excluded from the recovery experiments 3, 5 and 6");
        // Exp1 "identical cryptographic operations, sensor schedules, resource allocations, retransmission buffers".
        bool same1 = true;
        for (auto& p : experimentPoints(1, full)) same1 &= p.cfg.retransmission && p.cfg.recovery == Recovery::Rmfr && p.cfg.scheduler == Scheduler::Plosha;
        ASSERT(same1, "[EXP1-SAME] Exp1 variants share retransmission buffers, recovery and scheduler");
    }
    // ------------------------------------------------------------------
    TEST_SECTION("Prototype parameters the tex does not state (disclosed in the evidence)");
    {
        // The tex cites Table tab:experimental-parameters, which does not
        // exist. These are the values a reader can only find in the code;
        // the evidence document lists them, and this pins them so the
        // document cannot drift from the code.
        ASSERT(EPOCH_S == 60.0 && REPORTS_PER_SENSOR == 2, "[PARAM-WORKLOAD] Delta = 60 s, 2 reports per sensor per epoch");
        ASSERT(FOG_SPEED_SCALE == 1.0 / 500.0, "[PARAM-SPEED] fog node speed = host core / 500");
        ASSERT(NET_SENSOR_FOG_S == 0.005 && NET_FOG_CLOUD_S == 0.020 && NET_KRM_S == 0.010 && LINK_BYTES_PER_S == 12.5e6,
               "[PARAM-NET] sensor-fog 5 ms, fog-cloud 20 ms, KRM 10 ms, 100 Mbit/s uplink");
        ASSERT(HEARTBEAT_INTERVAL_S == 1.0 && T_HB_S == 3.0 && TELEMETRY_INTERVAL_S == 5.0 && T_CP_S == 2.0 &&
                   T_REC_S == 30.0 && T_COOL_S == 5.0 && ASSESS_INTERVAL_S == 5.0,
               "[PARAM-TIMING] heartbeat 1 s, T_hb 3 s, telemetry 5 s, T_cp 2 s, recovery deadline 30 s, T_cool 5 s, assessment 5 s");
        ASSERT(B_MAX == 3 && B_FAIL == 2 && C_MIN == 0.2 && C0 == 0.1 && QUEUE_CAPACITY == 64 && L_MAX_S == 1.0,
               "[PARAM-BUDGET] B_max 3, B_fail 2, c_min 0.2, c_0 0.1, queue 64, L_max 1 s");
        const auto w2 = phase2Weights();
        ASSERT(w2.alpha == 0.3 && w2.omega_w == 1.0 / 3 && w2.omega_q == 1.0 / 3 && w2.omega_l == 1.0 / 3 && w2.eta1 == 0.7 &&
                   w2.eta2 == 0.3,
               "[PARAM-W2] alpha 0.3, omega 1/3 each, eta 0.7/0.3");
        const auto wr = rmfrWeights();
        ASSERT(wr.rho1 == 0.5 && wr.rho2 == 0.25 && wr.rho3 == 0.25 && wr.alpha_c == 1.0 / 3 && wr.alpha_r == 1.0 / 3 &&
                   wr.alpha_k == 1.0 / 3 && wr.beta_r == 0.7 && wr.lambda_s == 0.5 && wr.lambda_v == 0.5,
               "[PARAM-WR] rho 0.5/0.25/0.25, alpha_c,r,k 1/3, beta_r 0.7, lambda 0.5/0.5");
        const auto t0 = initialThresholds();
        ASSERT(t0.tau_v == 0.8 && t0.tau_r == 0.45 && t0.tau_1 == 0.2 && t0.tau_2 == 0.3 && t0.tau_3 == 0.6 && t0.tau_f == 0.2,
               "[PARAM-TAU] tau(0) = [0.8, 0.45, 0.2, 0.3, 0.6, 0.2]");
        const auto ap = afltoParams();
        using A6 = std::array<double, 6>;
        const A6 mu6 = {0.02, 0.02, 0.02, 0.02, 0.02, 0.02};
        const A6 lo6 = {0.50, 0.20, 0.10, 0.15, 0.40, 0.05};
        const A6 hi6 = {0.99, 0.80, 0.40, 0.55, 0.95, 0.50};
        ASSERT(ap.omega1 == 0.5 && ap.gamma == 0.8 && ap.alpha_h == 0.6 && ap.kappa1 == 1.0 / 3 && ap.s_target == 0.95 &&
                   ap.ru_target == 0.3 && ap.rel_target == 0.9 && ap.epsilon == 0.01 && ap.delta_tau == 0.05 &&
                   ap.mu == mu6,
               "[PARAM-AFLTO] omega 0.5/0.5, gamma 0.8, alpha_h 0.6, kappa 1/3, targets 0.95/0.3/0.9, eps 0.01, delta 0.05, mu 0.02");
        ASSERT(ap.lower == lo6 && ap.upper == hi6,
               "[PARAM-AFLTO] bounds lower [0.5,0.2,0.1,0.15,0.4,0.05], upper [0.99,0.8,0.4,0.55,0.95,0.5]");
        ASSERT(BPV_POOL_SIZE == 2048 && BPV_SUBSET_K == 16 && D_MAX == 65535, "[PARAM-CRYPTO] BPV pool 2048, subset 16, d_max 65535");
        RunConfig def;
        ASSERT(def.num_sensors == 1000 && def.num_fog_nodes == 10, "[PARAM-DEFAULT] default 1000 sensors and ten fog nodes (tex 3871-3872)");
        CliOptions full;
        bool e4 = true;
        for (auto& p : experimentPoints(4, full)) {
            const std::string c = label(p, "condition");
            if (c == "elevated_risk") e4 &= p.cfg.initial_reliability == 0.5 && p.cfg.failures_per_epoch == 1;
            if (c == "reduced_capacity") e4 &= p.cfg.speed_multiplier == 0.5;
            if (c == "burst") e4 &= p.cfg.burst_multiplier == 1.5;
            if (c == "overload_failure") e4 &= p.cfg.burst_multiplier == 1.5 && p.cfg.speed_multiplier == 0.5 && p.cfg.failures_per_epoch == 1;
        }
        ASSERT(e4, "[PARAM-EXP4] Exp4 conditions: elevated risk Rel(0)=0.5 + 1 failure, reduced capacity 0.5x, burst 1.5x, overload 1.5x + 0.5x + 1 failure");
    }

    TEST_SECTION("Tooling: test runner and tex citations in code comments");
    {
        const std::string rt = slurp("run_tests.sh");
        const size_t g = rt.find("if [ \"$MODE\" != \"--no-sgx\" ]; then");
        const size_t t7 = rt.find("run_test \"T7:");
        const size_t t8 = rt.find("run_test \"T8:");
        ASSERT(g != std::string::npos && t7 != std::string::npos && t8 != std::string::npos && g < t7 && t7 < t8,
               "[TOOL-NOSGX] run_tests.sh --no-sgx skips T7/T8 (SGX hardware tests)");
    }
    {
        // Every "tex N" / "tex N-M" citation in the code must be listed here
        // and the cited tex lines must contain the listed text, so a citation
        // that drifts after a tex edit fails this test.
        const std::map<std::string, std::string> kw = {
        {"1765-1781", "DSP_i(t)=\\big("},
        {"1891-1901", "(g_i,Owner_i)"},
        {"1751-1755", "reserves sufficient processing resources"},
        {"1775-1776", "Standby delegation reserves resources"},
        {"1776-1781", "signed credential binding"},
        {"3889-3921", "\\label{tab:experimental-parameters}"},
        {"622-623", "Key rotation is enforced before counter exhaustion"},
        {"831-835", "generates a runtime status report"},
        {"831-845", "generates a runtime status report"},
        {"840-845", "\\sigma_i^{\\mathrm{stat}}"},
        {"848-866", "\\mathsf{RangeValid}(SR_i)"},
        {"873-875", "independently monitors communication"},
        {"1029-1046", "Status_i(t)="},
        {"1540-1548", "\\mathcal U_{i,e}^{\\mathrm{due}}(t)"},
        {"1765-1772", "DSP_i(t)=\\big("},
        {"1903-1912", "FSM_i(t)=\\big("},
        {"2081-2090", "T_i(t)=\\big("},
        {"2097-2099", "The cloud accepts"},
        {"2625-2634", "|\\mathcal E_{i,e}|d_{\\max}<n_P"},
        {"2802-2812", "\\mathsf{Valid}_{\\mathrm{rec}}(\\chi)"},
        {"3744-3750", "B_{\\mathrm{del}}"},
        {"4362-4365", "checkpointing trade-off"},
        {"4380-4383", "Durable storage and registration overhead"},
        {"4431-4433", "authenticated finalization before"},
        {"686-696", "d_{\\max}"},
        {"755-779", "RCState_{i,e}"},
        {"828-1073", "Authenticated Runtime State Collection"},
        {"916-922", "\\widehat{\\mathbf{State}}_i(t+1)"},
        {"916-1038", "\\widehat{\\mathbf{State}}_i(t+1)"},
        {"953-962", "Cap_i(t+1)"},
        {"982-987", "FE_i(t)="},
        {"1000-1004", "Risk_i(t)="},
        {"1013-1020", "unavailable nodes"},
        {"1029-1038", "Status_i(t)="},
        {"1085-1183", "Cost-Aware Adaptive Aggregation Planning"},
        {"1387", "served before the reports still waiting"},
        {"1099-1105", "a_i(t)="},
        {"1099-1163", "a_i(t)="},
        {"1116-1120", "b_i(t)="},
        {"1127-1134", "m^{*}="},
        {"1137-1176", "J_i'(m)"},
        {"1144-1163", "\\bar m_i="},
        {"1333-1453", "C_{\\mathrm{micro},k}"},
        {"1509-1521", "V_i^{\\mathrm{op}}(t)="},
        {"1524-1532", "\\Phi_i(t)="},
        {"1524-2024", "\\Phi_i(t)="},
        {"1593-2053", "Recovery Urgency Evaluation"},
        {"1599-1612", "RU_i(t)"},
        {"1620-1628", "failover condition"},
        {"1630-1651", "Mode_i(t)="},
        {"1646", "\\tau_1<\\tau_2<\\tau_3"},
        {"1657-1666", "\\mathsf{Allow}_i(t)"},
        {"1678-1679", "active flag is cleared upon"},
        {"1681-1686", "bypass the cooldown"},
        {"1690-1704", "N_i^{\\mathrm{act}}(e)"},
        {"1714-1730", "eligible candidate set"},
        {"1732-1742", "Each candidate is evaluated"},
        {"1944-1946", "retransmit missing report envelopes"},
        {"1999-2003", "assigned report contributions"},
        {"1999-2026", "assigned report contributions"},
        {"2006-2024", "observed node outage"},
        {"2118-2227", "Performance Evaluation"},
        {"2122-2129", "Score_i(t)="},
        {"2122-2221", "Score_i(t)="},
        {"2133-2197", "Hist_i(t+1)"},
        {"2143", "Hist_i(0)=1"},
        {"2200-2221", "\\mathcal T="},
        {"3344-3353", "\\|\\boldsymbol{\\tau}_i(t+1)"},
        {"3714-3719", "|CP_\\ell|"},
        {"3812-3815", "AES-256-GCM"},
        {"3870-3880", "Workloads."},
        {"3871-3872", "1,000 sensors"},
        {"3885", "m^*\\in[1,16]"},
        {"3922-3926", "development traces"},
        {"3928-3944", "Statistical Analysis."},
        {"3929", "30 independent runs"},
        {"3963-3982", "Flat-Epoch"},
        {"3993-4008", "end-to-end aggregation latency"},
        {"4042-4057", "ref22,ref37,ref38"},
        {"4059-4065", "affecting 20\\% of nodes"},
        {"4093-4098", "scheduling latency"},
        {"4095-4098", "baseline training costs"},
        {"4132-4141", "internal variants"},
        {"4132-4149", "ref24,ref37,ref38"},
        {"4149-4150", "excluded from native recovery"},
        {"4174-4177", "failure-detection latency"},
        {"4250-4253", "elevated failure risk"},
        {"4250-4254", "elevated failure risk"},
        {"4257-4259", "the selected $m^*$"},
        {"4262-4293", "J_i^{\\mathrm{obs}}(m)"},
        {"4270-4297", "empirical oracle"},
        {"4336-4361", "B_{\\mathrm{total}}"},
        {"4403-4405", "communication disruptions"},
        {"4407-4468", "post-recovery completeness"}
        };
        const std::string tex = slurp("../../../../References/PLOSHA-RMFR.tex");
        std::vector<std::string> tl;
        { size_t a = 0, b; while ((b = tex.find('\n', a)) != std::string::npos) { tl.push_back(tex.substr(a, b - a)); a = b + 1; } }
        auto nows = [](const std::string& x) { std::string o; for (char c : x) if (!std::isspace(static_cast<unsigned char>(c))) o += c; return o; };
        const char* files[] = {"../config.hpp", "../phases.hpp", "../phases.cpp", "../engine.hpp", "../engine.cpp",
                               "../experiments.hpp", "../experiments.cpp", "../crypto.hpp", "../crypto.cpp",
                               "../metrics.hpp", "../metrics.cpp", "../provenance.cpp", "../sev_snp_attest.cpp", "../main.cpp",
                               "test_equations.cpp", "test_crypto.cpp", "test_engine.cpp", "test_paper_trace.cpp",
                               "test_stats.py", "../../../../plots/stats.py", "../../../../plots/plot_experiments.py"};
        const std::regex rx(R"(\btex[ ~:]+([0-9]{3,4})(?:\s*-\s*([0-9]{3,4}))?)");
        // returns (citations, unlisted, wrong) for one source text
        auto scan = [&](const std::string& name, const std::string& src, bool quiet) {
            int n = 0, unknown = 0, wrong = 0;
            for (std::sregex_iterator it(src.begin(), src.end(), rx), end; it != end; ++it) {
                const std::string a = (*it)[1], b = (*it)[2];
                const std::string key = b.empty() ? a : a + "-" + b;
                ++n;
                auto k = kw.find(key);
                if (k == kw.end()) { ++unknown; if (!quiet) std::cerr << "  unlisted citation " << name << ": tex " << key << "\n"; continue; }
                const int lo = std::stoi(a), hi = b.empty() ? lo : std::stoi(b);
                std::string span;
                for (int l = lo; l <= hi && l <= static_cast<int>(tl.size()); ++l) span += tl[l - 1];
                if (nows(span).find(nows(k->second)) == std::string::npos) {
                    ++wrong; if (!quiet) std::cerr << "  citation " << name << ": tex " << key << " lacks '" << k->second << "'\n";
                }
            }
            return std::array<int, 3>{n, unknown, wrong};
        };
        int n = 0, unknown = 0, wrong = 0;
        for (const char* f : files) {
            const auto r = scan(f, slurp(f), false);
            n += r[0]; unknown += r[1]; wrong += r[2];
        }
        ASSERT(n > 50 && unknown == 0 && wrong == 0,
               "[TOOL-CITE] every tex line citation in the code points at the cited text (" << n << " citations)");
        // The check itself must catch drift: an unlisted line and a listed range
        // that no longer holds its text.
        const auto d1 = scan("planted", std::string("// independent runs (te") + "x 3881)", true);
        ASSERT(d1[1] == 1, "[TOOL-CITE] planted citation to an unlisted tex line is caught");
        const auto d2 = scan("planted", std::string("// Exp1 (te") + "x 3963-3982) and stats (te" + "x 3928-3944)", true);
        ASSERT(d2[0] == 2 && d2[1] == 0 && d2[2] == 0, "[TOOL-CITE] planted correct citations pass");
        for (int l = 3963; l <= 3982; ++l)  // move the cited text away from the cited lines
            if (tl[l - 1].find("Flat-Epoch") != std::string::npos) tl[l - 1] = "% planted";
        const auto d3 = scan("planted", std::string("// Exp1 (te") + "x 3963-3982)", true);
        ASSERT(d3[0] == 1 && d3[2] == 1, "[TOOL-CITE] citation whose tex text moved away is caught");
    }

    TEST_SECTION("Table tab:experimental-parameters equals the code (tex 3889-3921)");
    {
        const std::string tex = slurp("../../../../References/PLOSHA-RMFR.tex");
        const size_t a = tex.find("\\label{tab:experimental-parameters}");
        const size_t b = a == std::string::npos ? a : tex.find("\\end{tabular}", a);
        ASSERT(a != std::string::npos && b != std::string::npos, "[PAR-TABLE] tex has Table tab:experimental-parameters");
        const std::string tab = (a == std::string::npos || b == std::string::npos) ? "" : tex.substr(a, b - a);
        auto g = [](double v) { std::ostringstream o; o << v; return o.str(); };
        auto third = [&g](double v) { return std::fabs(v - 1.0 / 3) < 1e-12 ? std::string("1/3") : g(v); };
        auto vec = [&g](const std::array<double, 6>& v) {
            std::string s = "(";
            for (size_t i = 0; i < v.size(); ++i) {
                std::ostringstream o;
                o << std::fixed << std::setprecision(2) << v[i];
                s += (i ? "," : "") + o.str();
            }
            return s + ")";
        };
        const auto w2 = phase2Weights();
        const auto wr = rmfrWeights();
        const auto t0 = initialThresholds();
        const auto af = afltoParams();
        CliOptions full;
        const auto p2 = experimentPoints(2, full);
        const auto p6 = experimentPoints(6, full);
        bool same_mu = true;
        for (double m : af.mu) same_mu &= m == af.mu[0];
        std::vector<std::string> want = {
            "\\Delta=" + g(EPOCH_S) + "$\\,s",
            g(REPORTS_PER_SENSOR) + " reports per sensor per epoch",
            g(SENSORS_PER_NODE) + " sensors per node",
            "capability ratio " + g(HETEROGENEITY_RATIO) + ":1",
            "host core $/" + g(1.0 / FOG_SPEED_SCALE) + "$",
            "m^*\\in[1," + g(M_MAX) + "]$ ($[1," + g(M_MAX_SENSITIVITY) + "]$ in Exp.~4); fixed $m=" + g(FIXED_M) + "$; $r_0=" + g(RISK_PRIOR) + "$",
            "sensor--fog " + g(NET_SENSOR_FOG_S * 1000) + "\\,ms, fog--cloud " + g(NET_FOG_CLOUD_S * 1000) +
                "\\,ms, KRM " + g(NET_KRM_S * 1000) + "\\,ms; " + g(LINK_BYTES_PER_S * 8 / 1e6) + "\\,Mbit/s uplink",
            "heartbeat " + g(HEARTBEAT_INTERVAL_S) + "\\,s, $T_{hb}=" + g(T_HB_S) + "$\\,s; telemetry " +
                g(TELEMETRY_INTERVAL_S) + "\\,s (fresh " + g(TELEMETRY_FRESH_S) + "\\,s); $T_{cp}=" + g(T_CP_S) + "$\\,s",
            "$T_{rec}=" + g(T_REC_S) + "$\\,s; $T_{cool}=" + g(T_COOL_S) + "$\\,s; assessment every " + g(ASSESS_INTERVAL_S) + "\\,s",
            "$B_{\\max}=" + g(B_MAX) + "$, $B_{\\mathrm{fail}}=" + g(B_FAIL) + "$; $c_{\\min}=" + g(C_MIN) + "$, $c_0=" + g(C0) +
                "$; queue " + g(QUEUE_CAPACITY) + "; $L_{\\max}=" + g(L_MAX_S) + "$\\,s",
            "$\\alpha=" + g(w2.alpha) + "$; $\\omega_W=\\omega_Q=\\omega_L=" + third(w2.omega_w) + "$; $\\eta_1=" + g(w2.eta1) +
                "$, $\\eta_2=" + g(w2.eta2) + "$",
            "$\\rho=(" + g(wr.rho1) + "," + g(wr.rho2) + "," + g(wr.rho3) + ")$; $\\alpha_{c,r,k}=" + third(wr.alpha_c) +
                "$; $\\beta_r=" + g(wr.beta_r) + "$; $\\lambda_s=\\lambda_v=" + g(wr.lambda_s) + "$",
            "$\\boldsymbol\\tau(0)=(" + g(t0.tau_v) + "," + g(t0.tau_r) + "," + g(t0.tau_1) + "," + g(t0.tau_2) + "," +
                g(t0.tau_3) + "," + g(t0.tau_f) + ")$; bounds $" + vec(af.lower) + "$--$" + vec(af.upper) + "$",
            "$\\omega=(" + g(af.omega1) + "," + g(af.omega2) + ")$, $\\gamma=" + g(af.gamma) + "$, $\\alpha_h=" + g(af.alpha_h) +
                "$, $\\kappa_{1,2,3}=" + third(af.kappa1) + "$",
            "targets $(" + g(af.s_target) + "," + g(af.ru_target) + "," + g(af.rel_target) + ")$; $\\epsilon=" + g(af.epsilon) +
                "$, $\\delta_\\tau=" + g(af.delta_tau) + "$, $\\mu=" + g(af.mu[0]) + "$",
            "Paillier " + g(PAILLIER_KEY_BITS) + "-bit, BPV pool " + g(BPV_POOL_SIZE) + ", subset " + g(BPV_SUBSET_K) +
                "; $d_{\\max}=" + g(D_MAX) + "$",
            "AES-GCM rekey at $2^{" + g(std::log2(static_cast<double>(AEAD_KEY_USE_LIMIT / 2))) + "}$ messages per key",
            "burst $" + g(p2[0].cfg.burst_multiplier) + "\\times$ from epoch " + g(p2[0].cfg.burst_from_epoch) + "; " +
                g(p2[0].cfg.degrade_node_fraction * 100) + "\\% of nodes at $" + g(p2[0].cfg.degrade_speed_multiplier) +
                "\\times$ speed from epoch " + g(p2[0].cfg.degrade_from_epoch),
            "link disruption probability $10^{" + g(std::log10(p6[0].cfg.disruption_fraction)) + "}$ per report",
            g(NUM_EPOCHS) + " epochs per run; " + g(NUM_RUNS) + " independent runs",
        };
        int missing = 0;
        for (const auto& w : want)
            if (tab.find(w) == std::string::npos) {
                ++missing;
                std::cerr << "  table lacks: " << w << "\n";
            }
        ASSERT(same_mu, "[PAR-TABLE] one AFLTO rate mu for all thresholds (the table lists one value)");
        ASSERT(missing == 0 && want.size() == 20,
               "[PAR-TABLE] every Table tab:experimental-parameters entry equals the code constant (" << want.size() << " rows)");
        // Exp4 conditions as in the table.
        const auto p4 = experimentPoints(4, full);
        bool c4 = !p4.empty();
        for (const auto& p : p4) {
            const std::string cond = label(p, "condition");
            const auto& c = p.cfg;
            if (cond == "elevated_risk") c4 &= c.initial_reliability == 0.5 && c.failures_per_epoch == 1 && c.speed_multiplier == 1.0;
            if (cond == "reduced_capacity") c4 &= c.speed_multiplier == 0.5 && c.failures_per_epoch == 0;
            if (cond == "burst") c4 &= c.burst_multiplier == 1.5 && c.failures_per_epoch == 0;
            if (cond == "overload_failure") c4 &= c.burst_multiplier == 1.5 && c.speed_multiplier == 0.5 && c.failures_per_epoch == 1;
        }
        ASSERT(c4 && tab.find("elevated risk $Rel(0)=0.5$ + 1 failure; capacity $0.5\\times$; burst $1.5\\times$; overload = burst + capacity + 1 failure") != std::string::npos,
               "[PAR-TABLE] Exp4 conditions in the table match the Exp4 configuration");
    }

    TEST_RESULT();
}
