// T4: end-to-end simulation checks (Phase III-V) and the Exp1-6
// configuration against the paper's Experimental Setup.

#include "../config.hpp"
#include "../crypto.hpp"
#include "../engine.hpp"
#include "../experiments.hpp"
#include "../metrics.hpp"
#include "assert.hpp"

#include <cmath>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <fstream>
#include <string>
#include <thread>

using namespace plosha;

namespace {
const char* kDataset = "../../../../dataset/plosha_dataset.csv";
const char* kReferenceCalibration = "reference_calibration.txt";

struct Result {
    std::vector<EpochMetrics> ep;
    RunAudit audit;
};

Result run(const RunConfig& c, const SharedContext& ctx, uint64_t seed = 1) {
    Simulation s(c, ctx, seed);
    Result r;
    r.ep = s.run();
    r.audit = s.audit();
    return r;
}

double minOf(const Result& r, const std::string& k) {
    double m = 1e300;
    for (auto& e : r.ep) m = std::min(m, e.get(k));
    return m;
}
double maxOf(const Result& r, const std::string& k) {
    double m = -1e300;
    for (auto& e : r.ep) m = std::max(m, e.get(k));
    return m;
}
double meanOf(const Result& r, const std::string& k) {
    double s = 0;
    int n = 0;
    for (auto& e : r.ep)
        if (e.has(k)) {
            s += e.get(k);
            n++;
        }
    if (n == 0) throw std::runtime_error("metric never measured: " + k);
    return s / n;
}
double sumOrZero(const Result& r, const std::string& k) {  // absent metric counts as 0
    double s = 0;
    for (auto& e : r.ep)
        if (e.has(k)) s += e.get(k);
    return s;
}
double ops_ct_bytes(const PaillierKeyPair& kp) { return static_cast<double>(kp.pub().ciphertextBytes()); }
RunConfig small(int epochs = 4) {
    RunConfig c;
    c.num_sensors = 500;
    c.num_fog_nodes = 5;
    c.num_epochs = epochs;
    return c;
}
std::string label(const SweepPoint& p, const std::string& k) {
    for (auto& l : p.labels)
        if (l.first == k) return l.second;
    return "";
}
}  // namespace

int main() {
    PaillierKeyPair kp(2048, 256, 16);
    Dataset ds(kDataset);
    // Two calibrations. `cal` is measured on this machine: the calibration
    // sections and the cost-model ratio check use it. Scenario sections use a
    // fixed reference calibration (checked in), so their simulated timing and
    // therefore their pass/fail outcome are the same on every machine; a
    // machine whose primitives are slower must not turn a correct recovery
    // into a capacity failure inside a unit test.
    // PLOSHA_TEST_CALIBRATION=<file> replaces the reference (to replay a
    // calibration from another machine).
    const Calibration cal = calibrate(kp);
    const char* cal_env = std::getenv("PLOSHA_TEST_CALIBRATION");
    const Calibration refcal = readCalibration(cal_env ? cal_env : kReferenceCalibration);
    writeCalibration(refcal, "/tmp/plosha_test_calibration_used.txt");
    SharedContext mctx{kp, ds, cal};
    SharedContext ctx{kp, ds, refcal};

    TEST_SECTION("Credential and commitment checks refuse tampered inputs (tex 1776-1781, 2097-2099, 2802-2812)");
    {
        SigningKey krm, other;
        // Delegation credential "DEL" i cand e g kv slots t_exp (as sendDsp builds it).
        auto del = [](uint32_t cand, uint32_t g, double t_exp) {
            Bytes c = {'D', 'E', 'L'};
            putU32(c, 4); putU32(c, cand); putU32(c, 9); putU32(c, g); putU32(c, 1); putU32(c, 3); putU32(c, 5);
            putU64(c, static_cast<uint64_t>(t_exp * 1e6));
            return c;
        };
        const Bytes c = del(7, 2, 100.0), sg = krm.sign(c);
        auto chk = [&](const Bytes& m, const Bytes& s, uint32_t to, uint32_t g, double now) {
            return checkCredential(m, s, krm.pkey(), kDelRecipientOff, kDelGenOff, to, g, now);
        };
        ASSERT(chk(c, sg, 7, 2, 99.0) == CredCheck::Ok, "[CRED] valid delegation credential accepted");
        Bytes bad = c; bad[20] ^= 1;
        ASSERT(chk(bad, sg, 7, 2, 99.0) == CredCheck::BadSignature, "[CRED] tampered credential refused");
        ASSERT(chk(c, other.sign(c), 7, 2, 99.0) == CredCheck::BadSignature, "[CRED] credential signed by another key refused");
        ASSERT(chk(c, sg, 8, 2, 99.0) == CredCheck::WrongRecipient, "[CRED] credential for another recipient refused");
        ASSERT(chk(c, sg, 7, 3, 99.0) == CredCheck::StaleGeneration, "[CRED] stale generation refused");
        ASSERT(chk(c, sg, 7, 2, 100.0) == CredCheck::Expired && chk(c, sg, 7, 2, 150.0) == CredCheck::Expired,
               "[CRED] expired credential refused (t >= t_exp)");
        // Recovery credential: length-prefixed "REC" i cand e g kv slots t_exp (as transferSlots builds it).
        Bytes rc;
        putBytes(rc, Bytes{'R', 'E', 'C'});
        putU32(rc, 4); putU32(rc, 7); putU32(rc, 9); putU32(rc, 2); putU32(rc, 1); putU32(rc, 0);
        putU64(rc, static_cast<uint64_t>(120.0 * 1e6));
        const Bytes rs = krm.sign(rc);
        auto rchk = [&](uint32_t to, uint32_t g, double now) {
            return checkCredential(rc, rs, krm.pkey(), kRecRecipientOff, kRecGenOff, to, g, now);
        };
        ASSERT(rchk(7, 2, 119.0) == CredCheck::Ok && rchk(6, 2, 119.0) == CredCheck::WrongRecipient &&
                   rchk(7, 1, 119.0) == CredCheck::StaleGeneration && rchk(7, 2, 121.0) == CredCheck::Expired,
               "[CRED] recovery credential checks recipient, generation and expiry at its own offsets");
        // Commitment "CMT" i e g ...: cloud checks signature, generation, uniqueness.
        Bytes cm = {'C', 'M', 'T'};
        putU32(cm, 4); putU32(cm, 9); putU32(cm, 2); putU32(cm, 1);
        const Bytes cs = krm.sign(cm);
        std::set<std::pair<uint32_t, uint32_t>> acc;
        ASSERT(checkCommitment(cm, cs, krm.pkey(), 3, acc) == CommitCheck::StaleGeneration && acc.empty(),
               "[CMT] commitment under a stale generation refused");
        ASSERT(checkCommitment(cm, other.sign(cm), krm.pkey(), 2, acc) == CommitCheck::BadSignature,
               "[CMT] commitment not signed by the KRM refused");
        ASSERT(checkCommitment(cm, cs, krm.pkey(), 2, acc) == CommitCheck::Ok, "[CMT] valid commitment accepted");
        ASSERT(checkCommitment(cm, cs, krm.pkey(), 2, acc) == CommitCheck::Duplicate,
               "[CMT] second commitment for the same domain-epoch refused");
    }

    TEST_SECTION("Signed DSP, delegation credential, FSM and commitment carry every tex field (tex 1765-1781, 1903-1912, 2081-2090)");
    {
        // Each serializer must change its bytes when any one field changes, so
        // no field of the tex tuple can be left out of the signature.
        auto covers = [](auto base, auto ser, auto&& muts) {
            const Bytes ref = ser(base);
            int missed = 0;
            for (auto& m : muts) {
                auto x = base;
                m(x);
                if (ser(x) == ref) ++missed;
            }
            return missed;
        };
        DspFields d;
        d.i = 1; d.e = 2; d.g = 3; d.m = 4; d.h = Bytes(32, 7); d.versions = {1, 0, 2, 0};
        d.cap = 0.5; d.fe = 0.25; d.risk = 0.125; d.t_exp = 90.0;
        std::vector<std::function<void(DspFields&)>> dm = {
            [](DspFields& x) { x.i++; }, [](DspFields& x) { x.e++; }, [](DspFields& x) { x.g++; },
            [](DspFields& x) { x.m++; }, [](DspFields& x) { x.h[5] ^= 1; }, [](DspFields& x) { x.versions[1] = 9; },
            [](DspFields& x) { x.cap += 0.01; }, [](DspFields& x) { x.fe += 0.01; }, [](DspFields& x) { x.risk += 0.01; },
            [](DspFields& x) { x.t_exp += 1.0; }};
        ASSERT_EQ(covers(d, dspMessage, dm), 0, "[DSP-FIELDS] DSP signs i, e, g, h, m*, Ref(CP), Pred_l (Cap, FE, Risk) and t_exp");
        DelegationFields c;
        c.i = 1; c.cand = 6; c.e = 2; c.g = 3; c.kv = 4; c.slots = {5, 6}; c.t_exp = 90.0;
        std::vector<std::function<void(DelegationFields&)>> cm = {
            [](DelegationFields& x) { x.i++; }, [](DelegationFields& x) { x.cand++; }, [](DelegationFields& x) { x.e++; },
            [](DelegationFields& x) { x.g++; }, [](DelegationFields& x) { x.kv++; }, [](DelegationFields& x) { x.slots[1] = 7; },
            [](DelegationFields& x) { x.t_exp += 1.0; }};
        const Bytes cb = delegationCredential(c);
        ASSERT(covers(c, delegationCredential, cm) == 0 && getU32(cb, kDelRecipientOff) == 6 && getU32(cb, kDelGenOff) == 3,
               "[DEL-FIELDS] credential binds domain, recipient, epoch, generation, key version, slots and expiry");
        FsmFields fs;
        fs.i = 1; fs.e = 2; fs.g = 3; fs.h = Bytes(32, 7); fs.refs = {{0, 1, Bytes(32, 1)}, {3, 2, Bytes(32, 2)}};
        std::vector<std::function<void(FsmFields&)>> fm = {
            [](FsmFields& x) { x.i++; }, [](FsmFields& x) { x.e++; }, [](FsmFields& x) { x.g++; },
            [](FsmFields& x) { x.h[0] ^= 1; }, [](FsmFields& x) { x.refs[1].k++; }, [](FsmFields& x) { x.refs[1].version++; },
            [](FsmFields& x) { x.refs[0].digest[9] ^= 1; }, [](FsmFields& x) { x.refs.pop_back(); }};
        ASSERT_EQ(covers(fs, fsmMessage, fm), 0, "[FSM-FIELDS] FSM signs i, e, g, M and every Ref(CP) = (k, version, H(CP))");
        SigningKey krm, other;
        const Bytes fb = fsmMessage(fs), fsig = krm.sign(fb);
        ASSERT(checkFsm(fb, fsig, krm.pkey(), 1, 2, 3), "[FSM] valid FSM accepted");
        ASSERT(!checkFsm(fb, other.sign(fb), krm.pkey(), 1, 2, 3), "[FSM] FSM not signed by the KRM refused");
        ASSERT(!checkFsm(fb, fsig, krm.pkey(), 1, 2, 4) && !checkFsm(fb, fsig, krm.pkey(), 2, 2, 3) &&
                   !checkFsm(fb, fsig, krm.pkey(), 1, 3, 3),
               "[FSM] FSM for another domain, epoch or generation refused");
        CommitFields t;
        t.i = 1; t.e = 2; t.g = 3; t.owner = 4; t.h = Bytes(32, 7); t.C = Bytes(512, 9); t.r_digest = Bytes(32, 5);
        t.n_r = 10; t.v_rec = 0.5; t.rel = 0.75; t.mode = 2; t.complete = false;
        std::vector<std::function<void(CommitFields&)>> tm = {
            [](CommitFields& x) { x.i++; }, [](CommitFields& x) { x.e++; }, [](CommitFields& x) { x.g++; },
            [](CommitFields& x) { x.owner++; }, [](CommitFields& x) { x.h[1] ^= 1; }, [](CommitFields& x) { x.C[100] ^= 1; },
            [](CommitFields& x) { x.n_r++; }, [](CommitFields& x) { x.r_digest[2] ^= 1; }, [](CommitFields& x) { x.v_rec += 0.01; },
            [](CommitFields& x) { x.mode++; }, [](CommitFields& x) { x.rel += 0.01; }, [](CommitFields& x) { x.complete = true; }};
        const Bytes tb = commitmentMessage(t);
        ASSERT(covers(t, commitmentMessage, tm) == 0 && getU32(tb, kCmtDomainOff) == 1 && getU32(tb, kCmtEpochOff) == 2 &&
                   getU32(tb, kCmtGenOff) == 3,
               "[CMT-FIELDS] commitment signs i, e, g, Owner, h, C_final, R_final, V_rec, Mode, Rel and RecStatus");
    }

    TEST_SECTION("Calibration file round-trip and validation");
    {
        const std::string path = "/tmp/plosha_test_calibration.txt";
        writeCalibration(cal, path);
        const Calibration back = readCalibration(path);
        bool same = back.costs.beta_p == cal.costs.beta_p && back.costs.beta_c == cal.costs.beta_c &&
                    back.costs.beta_s == cal.costs.beta_s && back.costs.beta_rec == cal.costs.beta_rec;
        for (int i = 0; i < kOpCount; ++i)
            same = same && back.model.call_ms[i] == cal.model.call_ms[i] && back.model.byte_ms[i] == cal.model.byte_ms[i];
        ASSERT(same, "calibration survives write/read bit-exactly");
        // Rewrites one entry of the saved file and expects the reader to refuse it.
        auto refused = [&](const std::string& key, const std::string& value, bool drop) {
            std::ifstream in(path);
            std::string line, out;
            while (std::getline(in, line)) {
                if (line.rfind(key + " ", 0) == 0) {
                    if (drop) continue;
                    line = key + " " + value;
                }
                out += line + "\n";
            }
            const std::string bad = path + ".bad";
            std::ofstream(bad) << out;
            try { readCalibration(bad); } catch (const std::runtime_error&) { return true; }
            return false;
        };
        ASSERT(refused("call_ms.paillier_enc", "0", false), "zero primitive cost is rejected");
        ASSERT(refused("byte_ms.hmac", "-1e-9", false), "negative per-byte cost is rejected");
        ASSERT(refused("beta_rec", "0", false), "beta_rec = 0 is rejected");
        ASSERT(refused("call_ms.sign", "", true), "missing entry is rejected");
        ASSERT(refused("paillier_bits", "1024", false), "calibration for another key size is rejected");
        ASSERT(refused("load_threads", "0", false), "load_threads = 0 is rejected");
        ASSERT(refused("load_threads", "1.5", false), "fractional load_threads is rejected");
        ASSERT(refused("load_threads", "", true), "calibration without load_threads is rejected");
        {
            const Calibration c2 = calibrate(kp, 2);
            ASSERT(c2.load_threads == 2 && c2.model.valid(), "calibration under 2 concurrent threads is valid and records its load");
            writeCalibration(c2, path + ".2");
            ASSERT(readCalibration(path + ".2").load_threads == 2, "load_threads survives write/read");
        }
        PartitionCosts again = calibrateCosts(kp, cal.model);
        ASSERT(again.beta_p == cal.costs.beta_p && again.beta_rec == cal.costs.beta_rec,
               "Phase III betas are a deterministic function of the cost model");
    }

    TEST_SECTION("Reproducibility: same seed and calibration give identical runs on any thread");
    {
        RunConfig c = small(4);
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.failures_per_epoch = 2;
        c.failure_fraction = 0.5;
        Result r1 = run(c, mctx, 3);
        Result r2;
        std::thread th([&]() { r2 = run(c, mctx, 3); });
        th.join();
        bool same = r1.ep.size() == r2.ep.size();
        int differing = 0;
        for (size_t e = 0; same && e < r1.ep.size(); ++e)
            same = r1.ep[e].values.size() == r2.ep[e].values.size();
        for (size_t e = 0; same && e < r1.ep.size(); ++e)
            for (const auto& [k, v] : r1.ep[e].values)
                if (k != "selection_latency_ms" && (!r2.ep[e].has(k) || r2.ep[e].get(k) != v)) differing++;
        ASSERT(same && differing == 0, "every epoch metric bit-identical (" << differing << " differ)");
        ASSERT_EQ(r1.audit.reports_admitted, r2.audit.reports_admitted, "same admissions");
        ASSERT_EQ(r1.audit.failovers, r2.audit.failovers, "same failovers");
        ASSERT_EQ(r1.audit.modeled_cpu_ms, r2.audit.modeled_cpu_ms, "same modeled CPU");
        const double ratio = r1.audit.modeled_cpu_ms / r1.audit.measured_cpu_ms;
        ASSERT(ratio > 0.5 && ratio < 1.25, "cost model accounts for measured CPU (ratio " << ratio << ")");
    }

    TEST_SECTION("Failure-free Full PLOSHA: exact sums, full coverage");
    {
        Result r = run(small(), ctx);
        ASSERT_EQ(r.audit.domain_epochs, 20, "5 domains x 4 epochs");
        ASSERT_EQ(r.audit.decrypted_aggregates, 20, "every aggregate decrypted");
        ASSERT_EQ(r.audit.nonzero_sum_errors, 0, "E_sum = 0 for all aggregates");
        ASSERT_EQ(r.audit.reports_expected, 500 * 2 * 4, "N = sensors x R x epochs");
        ASSERT_EQ(r.audit.reports_admitted, r.audit.reports_expected, "every report admitted once");
        ASSERT_EQ(r.audit.coverage_violations, 0, "R subset E, disjoint slots");
        ASSERT_EQ(r.audit.failovers, 0, "no failover without failures");
        ASSERT_EQ(minOf(r, "v_rec"), 1.0, "V_rec = 1 in every epoch");
        ASSERT_EQ(minOf(r, "a_complete"), 1.0, "A_complete = 1");
        ASSERT_EQ(maxOf(r, "e_sum"), 0.0, "E_sum = 0");
        ASSERT(minOf(r, "m_selected") >= 1 && maxOf(r, "m_selected") <= M_MAX, "adaptive m* within [1, 16]");
        ASSERT_EQ(maxOf(r, "b_rec"), 0.0, "no recovery traffic");
        ASSERT(minOf(r, "b_data") > 0 && minOf(r, "b_coord") > 0, "data and coordination bytes measured");
        // Envelope = a_rid(28) + nonce(12) + CT(4+16) + tag(32) = 92 bytes.
        ASSERT_NEAR(meanOf(r, "b_data"), 500.0 * 2 * 92, 1e-6, "b_data = reports x serialized envelope size");
        ASSERT(minOf(r, "storage_bytes") > 0, "checkpoints stored in the cloud");
    }

    TEST_SECTION("Fixed-m and burst schedule are applied (Exp2 burst regression)");
    {
        RunConfig c = small(4);
        c.slot_policy = SlotPolicy::Fixed;
        c.fixed_m = 8;
        c.burst_from_epoch = 2;
        c.burst_multiplier = 1.5;
        Result r = run(c, ctx);
        ASSERT_EQ(minOf(r, "m_selected"), 8.0, "Fixed m = 8 every epoch");
        ASSERT_EQ(maxOf(r, "m_selected"), 8.0, "Fixed m = 8 every epoch (max)");
        ASSERT_EQ(r.audit.reports_expected, 500 * (2 + 2 + 3 + 3), "burst x1.5 gives 3 reports per sensor from epoch 2");
        RunConfig bad = small(2);
        bad.burst_from_epoch = 0;
        bad.burst_multiplier = 1.25;  // 2.5 reports is not a schedule
        bool threw = false;
        try { run(bad, ctx); } catch (const std::invalid_argument&) { threw = true; }
        ASSERT(threw, "non-integer report rate is rejected, not truncated");
    }

    TEST_SECTION("Node outage with DMC: checkpoint reuse, fenced failover, full recovery");
    {
        RunConfig c = small(4);
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.slot_policy = SlotPolicy::Fixed;
        c.fixed_m = 8;
        c.failures_per_epoch = 1;
        c.failure_fraction = 0.5;
        Result r = run(c, ctx);
        ASSERT_EQ(r.audit.nodes_failed, 4, "one crash per epoch");
        // Ownership changes only by failover (tex 1891-1901), so a later
        // outage can hit a node that owns no domain any more: every outage
        // of an owner must end in a failover.
        ASSERT(r.audit.owner_crashes >= 3 && r.audit.failovers >= r.audit.owner_crashes,
               "every owner outage triggers a failover (" << r.audit.failovers << " for " << r.audit.owner_crashes << ")");
        ASSERT_EQ(r.audit.nonzero_sum_errors, 0, "E_sum = 0 after recovery");
        ASSERT_EQ(minOf(r, "v_rec"), 1.0, "all reports recovered (retransmission on)");
        ASSERT_EQ(meanOf(r, "recovery_deadline_miss"), 0.0, "no recovery deadline miss");
        // Slots closed before t_fail - T_CP are durable: at 50% with m = 8 that
        // is at least 3 of 4 due slots.
        ASSERT(meanOf(r, "g_reuse") >= 0.6, "G_reuse >= 0.6 with m = 8 at mid-epoch");
        ASSERT_NEAR(meanOf(r, "n_rec"), meanOf(r, "n_due") - meanOf(r, "n_cp"), 1e-9, "N_rec = N_due - N_cp");
        const double det = meanOf(r, "detection_latency_ms");
        ASSERT(det >= (T_HB_S - HEARTBEAT_INTERVAL_S) * 1000 && det <= (T_HB_S + HEARTBEAT_INTERVAL_S) * 1000 + 50,
               "detection latency within heartbeat timeout bounds (" << det << " ms)");
        ASSERT(maxOf(r, "b_rec") > 0, "recovery traffic measured");
        ASSERT(r.audit.max_activations_per_domain_epoch <= r.audit.activation_bound, "activation bound holds");
        ASSERT(r.audit.owner_crashes > 0, "owner outages recorded");
        ASSERT_EQ(r.audit.owner_crashes,
                  r.audit.owner_crashes_fenced + r.audit.owner_crashes_undetected + r.audit.owner_crashes_no_candidate +
                      r.audit.owner_crashes_guard_blocked + r.audit.owner_crashes_unassessed,
                  "every owner outage has an allowed outcome");
        ASSERT_EQ(r.audit.owner_crashes_unexplained, 0, "no owner outage left unexplained");
        ASSERT_EQ(r.audit.owner_crashes_fenced, r.audit.owner_crashes, "owner outages end in a fenced failover");
        ASSERT_EQ(r.audit.unauthorized_unexplained, 0, "rejected reports only at reassigned slots or crashed nodes");
    }

    TEST_SECTION("Timing robustness: outage recovery holds for CPU 0.5x-1.3x the reference speed");
    {
        // A recovery that only works for one particular service time is a
        // race. Light load, so every scale must still recover every report.
        for (double scale : {0.5, 0.6, 0.8, 1.2, 1.3}) {
            Calibration sc = refcal;
            for (int i = 0; i < kOpCount; ++i) {
                sc.model.call_ms[i] *= scale;
                sc.model.byte_ms[i] *= scale;
            }
            SharedContext sctx{kp, ds, sc};
            for (bool dmc : {true, false}) {
                RunConfig c = small(3);
                c.num_sensors = 1000;
                c.num_fog_nodes = 10;
                c.slot_policy = SlotPolicy::Fixed;
                c.fixed_m = 8;
                c.dmc = dmc;
                c.failures_per_epoch = 1;
                c.failure_fraction = 0.5;
                Result r = run(c, sctx, 5);
                ASSERT_EQ(minOf(r, "v_rec"), 1.0,
                          "all reports recovered at CPU scale " << scale << (dmc ? " with" : " without") << " DMC");
                ASSERT_EQ(r.audit.owner_crashes_unexplained + r.audit.unauthorized_unexplained, 0,
                          "outcomes explained at CPU scale " << scale);
            }
        }
    }

    TEST_SECTION("Route-update race: reports lost at a crashed writer are all resent");
    {
        // A report generated while the old route is still in force reaches the
        // crashed writer and must be resent with the route update. The audit
        // tracks every lost report individually, so the check does not depend
        // on overload elsewhere.
        int failovers = 0;
        int64_t not_resent = 0, rejected = 0, unexplained = 0, duplicates = 0, sum_errors = 0;
        // Two and three outages per epoch: the first loses in-flight reports
        // without the fix, the second also exercises rejections at restarted
        // or reassigned writers.
        for (int fails : {2, 3})
        for (uint64_t seed = 1; seed <= 16; ++seed) {
            RunConfig c = small(3);
            c.num_sensors = 1000;
            c.num_fog_nodes = 10;
            c.failures_per_epoch = fails;
            c.failure_fraction = 0.5;
            Result r = run(c, ctx, seed);
            failovers += static_cast<int>(r.audit.failovers);
            not_resent += r.audit.lost_not_resent;
            rejected += r.audit.unauthorized_reports;
            unexplained += r.audit.unauthorized_unexplained;
            duplicates += r.audit.duplicates_rejected;
            sum_errors += r.audit.nonzero_sum_errors;
        }
        ASSERT(rejected > 0, "rejections at restarted or reassigned writers exercised (" << rejected << ")");
        ASSERT_EQ(unexplained, 0, "every rejected report is at a restarted node or a reassigned slot");
        ASSERT(failovers >= 60, "enough failovers exercised (" << failovers << ")");
        ASSERT_EQ(not_resent, 0, "every report lost at a crashed writer was resent (route-update race)");
        // Resends after a crash can deliver a report that was already
        // included; it must be rejected, not added a second time.
        ASSERT(duplicates > 0, "[DUP] resent reports already included are rejected as duplicates (" << duplicates << ")");
        ASSERT_EQ(sum_errors, 0, "E_sum = 0 with duplicates resent");
    }

    TEST_SECTION("Stale route at a live node: rejection explained by the slot reassignment");
    {
        // After a delegation or failover moves a slot, reports on the old
        // route reach a live node that is no longer the slot's writer. It
        // rejects them (AuthorizedWriter) and they are explained by the
        // reassignment, not by a crash. Three outages per epoch at 25% over
        // four epochs with m = 8 and seed 4, on nodes at 0.5x speed, produce such
        // rejections under the reference calibration.
        RunConfig c;
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.num_epochs = 4;
        c.failures_per_epoch = 3;
        c.failure_fraction = 0.25;
        c.speed_multiplier = 0.5;
        c.slot_policy = SlotPolicy::Fixed;
        c.fixed_m = 8;
        Result r = run(c, ctx, 4);
        ASSERT(r.audit.unauthorized_reassigned > 0,
               "reports rejected at a live node whose slot was reassigned (" << r.audit.unauthorized_reassigned << ")");
        ASSERT_EQ(r.audit.unauthorized_unexplained, 0,
                  "every rejected report is at a restarted node or a reassigned slot (stale route at a live node)");
        ASSERT_EQ(r.audit.lost_not_resent, 0, "every report lost at a crashed writer was resent (stale route at a live node)");
    }

    TEST_SECTION("U_due after a crash covers slots delegated away on a stale route");
    {
        // A slot delegated away by an owner shortly before it crashes keeps
        // its old route at the sensors until the DSP route update arrives, so
        // its reports reach the dead owner. The failover does not transfer that
        // slot, yet the reports are missing and due: U_due = E_due \ R (tex
        // 1540-1548) must include them in the failover's retransmission batch
        // (counted as lost_outside_moved). Four outages per epoch at 50% with
        // m = 8 and seed 20, on nodes at 0.5x speed, produce such reports under the
        // reference calibration.
        RunConfig c;
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.num_epochs = 4;
        c.failures_per_epoch = 4;
        c.failure_fraction = 0.5;
        c.speed_multiplier = 0.5;
        c.slot_policy = SlotPolicy::Fixed;
        c.fixed_m = 8;
        Result r = run(c, ctx, 20);
        const int64_t outside = r.audit.lost_outside_moved, not_resent = r.audit.lost_not_resent,
                      delegations = r.audit.delegations_active, failovers = r.audit.failovers;
        ASSERT(delegations > 0 && failovers > 0, "delegations (" << delegations << ") and failovers (" << failovers << ") exercised");
        ASSERT(outside > 0, "reports lost on a stale route at a crashed owner were resent via U_due (" << outside << ")");
        ASSERT_EQ(not_resent, 0, "every report lost at a crashed writer was resent (stale delegated route)");
    }

    TEST_SECTION("Failover while a delegation is in flight: the delegated slots move to the new owner");
    {
        // The owner fails over while a delegation it issued is still in
        // flight: the slots' route still names the failed owner. Failover
        // takes those slots over with the rest; the delegation credential,
        // issued under the old generation, is refused if it still arrives,
        // and returns nothing. Four outages per epoch at 25% over four epochs
        // with m = 4 and seed 3, on nodes at 0.25x speed so that credentials wait behind
        // reports, hits this under the reference calibration.
        RunConfig c;
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.num_epochs = 4;
        c.failures_per_epoch = 4;
        c.failure_fraction = 0.25;
        c.speed_multiplier = 0.25;
        c.slot_policy = SlotPolicy::Fixed;
        c.fixed_m = 4;
        Result r = run(c, ctx, 3);
        ASSERT(r.audit.failover_inflight_slots > 0,
               "in-flight delegated slots taken over at failover (" << r.audit.failover_inflight_slots << ")");
        ASSERT_EQ(r.audit.lost_not_resent, 0, "every report lost at a crashed writer was resent (in-flight delegation)");
    }

    TEST_SECTION("Recovery target lost, and nodes restarting inside a recovery window (tex 1678-1679)");
    {
        // A failover or delegation target that crashes before the operation
        // completes terminates it: Active is cleared on detection, otherwise
        // every later non-emergency recovery of the domain-epoch is refused.
        // A node that restarts re-attests as a new enclave without the state
        // it held: domain-epochs still in their recovery window that it owned
        // are reassessed (failover), and slots it wrote go back to the owner.
        // Four outages per epoch at 25% over four epochs with m = 8 and seed 1, on nodes
        // at 0.2x speed, hits all three under the reference calibration.
        RunConfig c;
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.num_epochs = 4;
        c.failures_per_epoch = 4;
        c.failure_fraction = 0.25;
        c.speed_multiplier = 0.2;
        c.slot_policy = SlotPolicy::Fixed;
        c.fixed_m = 8;
        Result r = run(c, ctx, 1);
        ASSERT(r.audit.recovery_terminated > 0,
               "recovery operation terminated when its target failed (" << r.audit.recovery_terminated << ")");
        ASSERT(r.audit.restart_revoked_owner > 0,
               "restarted owner loses its open domain-epochs (" << r.audit.restart_revoked_owner << ")");
        ASSERT(r.audit.restart_revoked_slots > 0,
               "restarted writer loses its slots (" << r.audit.restart_revoked_slots << ")");
        ASSERT_EQ(r.audit.lost_not_resent, 0, "every report lost at a crashed writer was resent (restarts)");
        ASSERT_EQ(r.audit.coverage_violations, 0, "coverage invariant holds (restarts)");
    }

    TEST_SECTION("Simultaneous outages: replacements are reserved, frozen epochs are not interrupted (tex 1751-1755)");
    {
        // Three of ten nodes crash together, so several domains look for a
        // replacement between two telemetry reports. Each selected node is
        // reserved, so no node takes over two domains in one epoch.
        RunConfig c;
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.num_epochs = 4;
        c.failures_per_epoch = 3;
        c.failure_fraction = 0.5;
        Result r = run(c, ctx, 23);
        ASSERT(r.audit.failovers >= 6, "several domains fail over (" << r.audit.failovers << ")");
        ASSERT_EQ(r.audit.max_domains_taken_over, 1, "[RESERVE] a replacement takes over one domain per epoch");
        ASSERT(r.audit.failbacks > 0, "domains return to restarted nodes (" << r.audit.failbacks << ")");
        ASSERT_EQ(r.audit.max_domains_owned_at_start, 1,
                  "[FAILBACK] every epoch starts with one domain per available node");
        // A mid-epoch crash falls exactly on the previous epoch's recovery
        // deadline. That epoch's state is frozen: it is not an outage with
        // zero recovery time. Ref. [24] never recovers lost reports, so its
        // previous epochs are still open at the deadline.
        c.slot_policy = SlotPolicy::Fixed;
        c.fixed_m = 1;
        c.dmc = false;
        c.recovery = Recovery::Ref24;
        Result q = run(c, ctx, 23);
        ASSERT(q.audit.crashes_after_freeze > 0,
               "crashes at a previous epoch's deadline exercised (" << q.audit.crashes_after_freeze << ")");
        ASSERT(q.audit.min_outage_window_s >= 0.5 * EPOCH_S + T_REC_S - 1e-6,
               "[FREEZE] a frozen domain-epoch records no outage (shortest window " << q.audit.min_outage_window_s << " s)");
        ASSERT_NEAR(minOf(q, "recovery_latency_ms"), 60000.0, 1e-3,
                    "[FREEZE] unrecovered mid-epoch outages all last until the deadline");
        // Ref. [37]/[38] replicas are spread over the nodes, not all placed
        // on the one that is least loaded when the epoch is planned.
        c.recovery = Recovery::Ref37;
        Result b = run(c, ctx, 23);
        ASSERT(b.audit.max_backups_per_node >= 1 && b.audit.max_backups_per_node <= 2,
               "[BACKUP] replicas spread over the nodes (at most " << b.audit.max_backups_per_node << " per node)");
    }

    TEST_SECTION("V_exec counts a node's own assigned contributions (tex 1999-2026)");
    {
        // Light load, no crash, low initial reliability: owners delegate micro-slots
        // and every report is registered, so no node failed any report that
        // was its own, whoever wrote the slot in the end.
        RunConfig c = small(6);
        c.initial_reliability = 0.5;
        Result r = run(c, ctx, 31);
        ASSERT(r.audit.delegations_active > 0,
               "micro-slots delegated by live owners (" << r.audit.delegations_active << ")");
        ASSERT_NEAR(minOf(r, "v_rec"), 1.0, 1e-12, "every report registered (delegation, no crash)");
        ASSERT_NEAR(r.audit.min_live_exec_fraction, 1.0, 1e-12,
                    "[VEXEC] handed-over micro-slots are not charged to the previous writer");
        // With crashes, a replacement restores checkpoints that the failed
        // node registered. They are not contributions the replacement missed.
        c.initial_reliability = 1.0;
        c.failures_per_epoch = 1;
        c.failure_fraction = 0.5;
        Result q = run(c, ctx, 31);
        ASSERT(q.audit.failovers > 0, "failovers exercised (" << q.audit.failovers << ")");
        ASSERT_NEAR(minOf(q, "v_rec"), 1.0, 1e-12, "every report registered (failover)");
        ASSERT_NEAR(q.audit.min_live_exec_fraction, 1.0, 1e-12,
                    "[VEXEC] restored checkpoints are not charged to the replacement");
    }

    TEST_SECTION("Delegation under burst and degraded nodes");
    {
        RunConfig c = small(6);
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.burst_from_epoch = 2;
        c.burst_multiplier = 1.5;
        c.degrade_from_epoch = 3;
        c.degrade_node_fraction = 0.2;
        c.degrade_speed_multiplier = 0.25;
        c.speed_multiplier = 0.5;  // enough load for degraded owners to delegate
        Result r = run(c, ctx, 2);
        ASSERT(r.audit.delegations_active + r.audit.delegations_standby > 0, "degraded owners delegate");
        ASSERT_EQ(r.audit.unauthorized_unexplained, 0, "rejections only at reassigned slots (delegation)");
        ASSERT_EQ(r.audit.nonzero_sum_errors, 0, "E_sum = 0 with delegated slots");
        // B_del (DSP, credential, keys, route updates) is recovery traffic
        // (tex 3744-3750); the recipient verifies the credential (tex 1776-1781).
        const double b_del = sumOrZero(r, "b_del"), b_rec = sumOrZero(r, "b_rec");
        std::cout << "  info: b_del " << b_del << " B, b_rec " << b_rec << " B, failovers " << r.audit.failovers
                  << ", micro-recoveries " << r.audit.micro_recoveries << "\n";
        ASSERT(b_del > 0 && b_rec == sumOrZero(r, "b_rec_other") + b_del,
               "[B_DEL] delegation traffic is part of B_rec (b_rec " << b_rec << " = other + b_del " << b_del << ")");
        ASSERT(r.audit.delegation_credentials_verified > 0 &&
                   r.audit.delegation_credentials_verified <= r.audit.delegation_credentials_issued,
               "[DEL-CRED] recipients verified the delegation credentials (" << r.audit.delegation_credentials_verified
                                                                            << " of " << r.audit.delegation_credentials_issued << ")");
    }

    TEST_SECTION("Checkpoints are served before waiting reports (tex 1387)");
    {
        // Slow nodes under a burst: reports wait when the slots close.
        RunConfig c = small(4);
        c.speed_multiplier = 0.4;
        c.burst_from_epoch = 1;
        c.burst_multiplier = 1.5;
        c.slot_policy = SlotPolicy::Fixed;
        c.fixed_m = 8;
        Result r = run(c, ctx, 3);
        ASSERT(r.audit.checkpoints_registered > 0, "[CP-PRIO] checkpoints registered under load");
        ASSERT_EQ(r.audit.max_jobs_before_checkpoint, 0, "[CP-PRIO] no waiting report is served before a checkpoint");
        ASSERT_EQ(r.audit.slots_closed_early, 0, "[CP-PRIO] a slot closes only after the reports queued before it");
        ASSERT_EQ(r.audit.nonzero_sum_errors, 0, "[CP-PRIO] sums stay exact");
    }

    TEST_SECTION("b_i uses the per-report cost measured at the owner (tex 1116-1120)");
    {
        for (SlotPolicy pol : {SlotPolicy::Adaptive, SlotPolicy::RiskOnly}) {
            RunConfig c = small(6);
            c.slot_policy = pol;
            c.speed_multiplier = 0.5;  // measured cost differs clearly from the calibrated one
            Simulation s(c, ctx, 4);
            s.run();
            std::map<std::pair<int, int>, InstanceRecord> rec;
            for (const auto& x : s.instances()) rec[{x.domain, x.epoch}] = x;
            ASSERT_EQ(rec.size(), size_t{30}, "[BETA-REC] one record per domain-epoch");
            const double alpha = phase2Weights().alpha;
            bool calibrated = true, smoothed = true, differs = true;
            for (int i = 0; i < c.num_fog_nodes; ++i) {
                double est = 0;
                for (int e = 0; e < c.num_epochs; ++e) {
                    const InstanceRecord& x = rec.at({i, e});
                    // Planned before epoch e-1 is finalized: epochs up to e-2 are known.
                    if (e >= 2) {
                        const double y = rec.at({i, e - 2}).per_report;
                        est = e == 2 ? y : alpha * y + (1 - alpha) * est;
                        smoothed &= std::fabs(x.beta_rec - est) <= 1e-9 * est;
                    } else {
                        calibrated &= x.beta_rec == refcal.costs.beta_rec;
                    }
                }
                differs &= std::fabs(est / refcal.costs.beta_rec - 1) > 0.05;
            }
            ASSERT(calibrated, "[BETA-REC] calibrated cost before the first measurement");
            ASSERT(smoothed, "[BETA-REC] smoothed measured cost of the owner afterwards");
            ASSERT(differs, "[BETA-REC] measured cost differs from the calibrated constant in this scenario");
        }
    }

    TEST_SECTION("b_i uses at least the prior risk r_0 (tex 1116-1120)");
    {
        for (SlotPolicy pol : {SlotPolicy::Adaptive, SlotPolicy::RiskOnly}) {
            RunConfig c = small(3);
            c.slot_policy = pol;
            Simulation s(c, ctx, 4);
            s.run();
            const double n = 2.0 * c.num_sensors / c.num_fog_nodes;
            bool formula = true, idle_seen = false, durable = true;
            for (const auto& x : s.instances()) {
                formula &= std::fabs(x.plan_b - std::max(x.risk, RISK_PRIOR) * x.beta_rec * n) <= 1e-9 * x.plan_b;
                if (x.epoch == 0 && x.risk == 0) idle_seen = true;
                if (x.epoch == 0) durable &= x.m > 1;
            }
            ASSERT(idle_seen, "[R0] Risk = 0 before the first measurement");
            ASSERT(formula, "[R0] b = max(Risk, r_0) beta_rec N");
            ASSERT(durable, "[R0] the first epoch has more than one micro-slot");
        }
    }

    TEST_SECTION("Paper protocol checks inside the engine");
    {
        // Two outages per epoch: status reports, assessment scope, manifests,
        // recovery credentials, FSM and cloud-verified commitments.
        RunConfig c = small(4);
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.failures_per_epoch = 2;
        c.failure_fraction = 0.5;
        c.speed_multiplier = 0.5;  // enough load for owners to turn critical
        Result r = run(c, ctx, 4);
        const RunAudit& a = r.audit;
        ASSERT(a.status_accepted > 0 && a.status_rejected_replay == 0 && a.status_rejected_range == 0,
               "[SR] KRM accepted signed status reports, none replayed or out of range (" << a.status_accepted << ")");
        ASSERT(a.assess_skipped_stable > 0, "[ASSESS] stable owners are not assessed periodically (" << a.assess_skipped_stable << " skipped)");
        ASSERT(a.assess_critical + a.assess_unavailable > 0, "[ASSESS] critical or unavailable owners are assessed");
        ASSERT_EQ(a.manifests_range_checked, a.domain_epochs, "[RANGE] every manifest passed |E| d_max < n_P");
        ASSERT(a.failovers > 0 && a.recovery_creds_verified > 0,
               "[REC-CRED] replacements verified RC and FSM (" << a.recovery_creds_verified << " for " << a.failovers << " failovers)");
        ASSERT_EQ(a.commitments_verified, a.domain_epochs, "[CMT] cloud verified one commitment per domain-epoch");
        ASSERT_EQ(a.key_rotations_forced, 0, "[KEYUSE] no key reaches half the AEAD limit in a run");
        ASSERT(a.failovers > 0 && a.generation_changes == a.failovers + a.failbacks,
               "[OWNER] one ownership generation per failover or return (" << a.generation_changes << " for " << a.failovers
                   << " + " << a.failbacks << ")");
        // Overloaded nodes, no outage: a domain that fails over away from a
        // node that is still available must not go back to it.
        c.num_epochs = 6;
        c.failures_per_epoch = 0;
        c.speed_multiplier = 0.2;
        Result o = run(c, ctx, 3);
        ASSERT(o.audit.failovers > 0 && o.audit.moves_kept > 0 && o.audit.failbacks == 0,
               "[FAILBACK] domains moved away from an available node stay (" << o.audit.moves_kept << " epoch starts, "
                   << o.audit.failbacks << " returns)");
    }

    TEST_SECTION("External baselines inside the common engine");
    {
        // Ref. [24]: native Paillier + ECDSA report, exact sum, no sensor buffer.
        RunConfig c = small(3);
        c.slot_policy = SlotPolicy::Fixed;
        c.fixed_m = 1;
        c.dmc = false;
        c.recovery = Recovery::Ref24;
        Result r = run(c, ctx);
        const double env24 = 28 + ops_ct_bytes(kp) + kSigBytes;
        ASSERT_NEAR(meanOf(r, "b_data"), 500.0 * 2 * env24, 1e-6, "Ref24 report = a_rid + Paillier ciphertext + signature");
        ASSERT_EQ(r.audit.nonzero_sum_errors, 0, "Ref24 E_sum = 0 (aggregated under Paillier as received)");
        ASSERT_EQ(r.audit.reports_admitted, r.audit.reports_expected, "Ref24 failure-free: every report admitted");
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.failures_per_epoch = 1;
        c.retransmission = true;  // Ref24 has no buffer: the flag must not resend
        Result r24 = run(c, ctx);
        ASSERT(minOf(r24, "v_rec") < 1.0, "Ref24 loses the crashed edge's reports even with retransmission on");
        // Ref. [37]: passive replica, re-inclusion after failover.
        c.recovery = Recovery::Ref37;
        Result r37 = run(c, ctx);
        ASSERT(sumOrZero(r37, "b_rep") > 0, "Ref37 replicates report envelopes");
        ASSERT(r37.audit.backup_failovers > 0, "Ref37 fails over to the replica");
        ASSERT(r37.audit.replica_reincluded > 0, "Ref37 re-includes replicated reports without sensor traffic");
        ASSERT_EQ(r37.audit.nonzero_sum_errors, 0, "Ref37 E_sum = 0");
        // Ref. [38]: standby sync every 5 s, failover to the standby.
        c.recovery = Recovery::Ref38;
        c.fixed_m = REF38_SYNC_SLOTS;
        c.dmc = true;
        Result r38 = run(c, ctx);
        ASSERT(sumOrZero(r38, "b_mig") > 0, "Ref38 standby sync traffic measured");
        ASSERT(r38.audit.backup_failovers > 0, "Ref38 fails over to the standby");
        ASSERT_EQ(r38.audit.nonzero_sum_errors, 0, "Ref38 E_sum = 0");
        // Ref. [22]: FedDQN scheduler, deterministic and federated.
        RunConfig d = small(6);
        d.num_sensors = 1000;
        d.num_fog_nodes = 10;
        d.burst_from_epoch = 2;
        d.burst_multiplier = 1.5;
        d.scheduler = Scheduler::Ref22;
        Result a1 = run(d, ctx, 4), a2 = run(d, ctx, 4);
        ASSERT(sumOrZero(a1, "b_fed") > 0, "Ref22 federated averaging traffic measured");
        ASSERT_EQ(a1.audit.delegations_active, a2.audit.delegations_active, "Ref22 decisions reproducible");
        ASSERT_EQ(meanOf(a1, "workload_imbalance"), meanOf(a2, "workload_imbalance"), "Ref22 outcome reproducible");
        for (Scheduler s : {Scheduler::Ref37, Scheduler::Ref38}) {
            d.scheduler = s;
            Result b = run(d, ctx, 4);
            ASSERT_EQ(b.audit.nonzero_sum_errors + b.audit.unauthorized_unexplained, 0,
                      "baseline scheduler keeps exact sums and authorized writers");
        }
    }

    TEST_SECTION("Node outage without DMC: nothing durable before epoch close");
    {
        RunConfig c = small(3);
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.slot_policy = SlotPolicy::Fixed;
        c.fixed_m = 8;
        c.dmc = false;
        c.failures_per_epoch = 1;
        Result r = run(c, ctx);
        ASSERT_EQ(meanOf(r, "g_reuse"), 0.0, "G_reuse = 0 without DMC");
        ASSERT_EQ(meanOf(r, "n_rec"), meanOf(r, "n_due"), "N_rec = N_due without DMC");
        ASSERT_EQ(minOf(r, "v_rec"), 1.0, "retransmission still recovers everything");
    }

    TEST_SECTION("Retransmission disabled: lost reports stay lost and are counted");
    {
        RunConfig c = small(3);
        c.num_sensors = 1000;
        c.num_fog_nodes = 10;
        c.failures_per_epoch = 1;
        c.retransmission = false;
        Result r = run(c, ctx);
        ASSERT(minOf(r, "v_rec") < 1.0, "V_rec < 1 when the crashed node's open reports are not resent");
        ASSERT_EQ(meanOf(r, "recovery_deadline_miss"), 1.0, "recovery target missed every time");
        ASSERT(meanOf(r, "a_complete") < 1.0, "A_complete < 1");
        ASSERT_EQ(r.audit.nonzero_sum_errors, 0, "partial results still sum exactly");
    }

    TEST_SECTION("Communication disruptions: partial results, policy acceptance");
    {
        RunConfig c = small(3);
        c.disruption_fraction = 0.02;
        Result r = run(c, ctx);
        ASSERT(meanOf(r, "v_rec") < 1.0 && meanOf(r, "v_rec") > 0.9, "V_rec reflects ~2% disrupted reports");
        ASSERT(meanOf(r, "a_service_090") >= meanOf(r, "a_service_095"), "A_service monotone in tau_app (0.90 >= 0.95)");
        ASSERT(meanOf(r, "a_service_095") >= meanOf(r, "a_service_100"), "A_service monotone in tau_app (0.95 >= 1.00)");
        ASSERT_NEAR(meanOf(r, "a_service_100"), meanOf(r, "a_complete"), 1e-12, "tau_app = 1 equals A_complete");
        const double s = meanOf(r, "frac_complete") + meanOf(r, "frac_partial_accepted_095") +
                         meanOf(r, "frac_partial_rejected_095") + meanOf(r, "frac_uncommitted");
        ASSERT_NEAR(s, 1.0, 1e-12, "outcome fractions partition all domain-epochs");
        ASSERT_EQ(r.audit.nonzero_sum_errors, 0, "included-sum error 0");
    }

    TEST_SECTION("Matched traces: same seed, same workload across variants");
    {
        RunConfig a = small(2), b = small(2);
        b.slot_policy = SlotPolicy::Fixed;
        b.dmc = false;
        Result ra = run(a, ctx, 9), rb = run(b, ctx, 9);
        ASSERT_EQ(meanOf(ra, "b_data"), meanOf(rb, "b_data"), "identical report trace (data bytes)");
        ASSERT_EQ(ra.audit.reports_expected, rb.audit.reports_expected, "identical expected reports");
        Result rc = run(a, ctx, 10);
        ASSERT_EQ(rc.audit.reports_expected, ra.audit.reports_expected, "seed changes phases, not counts");
    }

    TEST_SECTION("Exp4 empirical oracle (tex 4262-4293)");
    {
        // Policy chose m* = 6 with Risk 0.5. Its own trajectory is not used:
        // every m is costed on the fixed-m records with the policy's Risk.
        InstanceRecord pol{3, 1, 6, 0.5, /*j_obs*/ 1.0, 0.5, 1.0};
        std::vector<InstanceRecord> fixed;
        for (int m = 1; m <= M_MAX; ++m) {
            // C^cp = m, C^rec = 32/m: J(m) = m + 0.5 * 32/m = m + 16/m, min at m = 4.
            // Each record's own Risk (0.9) would put the minimum elsewhere.
            InstanceRecord f{3, 1, m, /*own risk*/ 0.9, 0, static_cast<double>(m), 32.0 / m};
            fixed.push_back(f);
        }
        int om = -1;
        const double g = empiricalGap(pol, fixed, &om);
        const double j6 = 6 + 16.0 / 6, j4 = 4 + 16.0 / 4;
        ASSERT_EQ(om, 4, "oracle picks argmin over m in [1, 16] with the policy's Risk");
        ASSERT_NEAR(g, (j6 - j4) / j4, 1e-12, "G_opt = (J(m*) - J(oracle)) / J(oracle) on the fixed-m records");
        InstanceRecord at_oracle = pol;
        at_oracle.m = 4;
        ASSERT_EQ(empiricalGap(at_oracle, fixed, nullptr), 0.0, "G_opt = 0 when m* is the oracle");
        bool threw = false;
        try { empiricalGap(pol, std::vector<InstanceRecord>(fixed.begin(), fixed.end() - 1), nullptr); }
        catch (const std::runtime_error&) { threw = true; }
        ASSERT(threw, "oracle refuses a sweep missing some m");
    }

    TEST_SECTION("Results writer refuses unmeasured columns");
    {
        MetricsCollector mc;
        EpochMetrics e;
        e.set("x", 1.0);
        mc.recordEpoch(e);
        mc.commitRun();
        auto row = mc.summarize({{"variant", "v"}});
        bool threw = false;
        try {
            MetricsCollector::writeResultsFile("/tmp/plosha_test_results.csv", {"x", "never_measured"}, {row});
        } catch (const std::runtime_error&) { threw = true; }
        ASSERT(threw, "a column no epoch measured is an error, not a zero");
    }

    TEST_SECTION("Exp1-6 configuration matches the paper");
    {
        CliOptions o;
        o.epochs = NUM_EPOCHS;
        ASSERT_EQ(NUM_EPOCHS, 30, "30 epochs per run");
        ASSERT_EQ(NUM_RUNS, 30, "30 independent runs");
        ASSERT_EQ(FIXED_M, 8, "Fixed m = 8");
        ASSERT_EQ(M_MAX, 16, "m* in [1, 16]");
        ASSERT_EQ(M_MAX_SENSITIVITY, 20, "sensitivity sweep to 20");
        ASSERT_EQ(PAILLIER_KEY_BITS, 2048, "2048-bit Paillier");
        ASSERT_EQ(HETEROGENEITY_RATIO, 5.0, "capability ratio 5:1");
        // Exp1
        auto p1 = experimentPoints(1, o);
        std::set<std::string> v1, sA;
        int nB = 0;
        for (auto& p : p1) {
            v1.insert(p.variant());
            if (label(p, "scenario") == "A") {
                sA.insert(label(p, "sensors"));
                ASSERT(p.cfg.failures_per_epoch == 0, "Exp1 A failure-free");
                ASSERT(p.cfg.num_sensors == 100 * p.cfg.num_fog_nodes, "Exp1 A 100 sensors/node");
            } else {
                nB++;
                ASSERT(p.cfg.num_sensors == 1000 && p.cfg.num_fog_nodes == 10 && p.cfg.failures_per_epoch == 1,
                       "Exp1 B 1000/10 one failure");
            }
            const std::string v = p.variant();
            const bool dmc = v == "fixed_dmc" || v == "full_plosha";
            ASSERT(p.cfg.dmc == dmc, "Exp1 " << v << " DMC flag");
            if (v == "flat_epoch") ASSERT(p.cfg.slot_policy == SlotPolicy::Fixed && p.cfg.fixed_m == 1, "Flat-Epoch single slot");
            if (v == "fixed_slot" || v == "fixed_dmc") ASSERT(p.cfg.slot_policy == SlotPolicy::Fixed && p.cfg.fixed_m == 8, v << " m = 8");
            if (v == "adaptive_slot" || v == "full_plosha") ASSERT(p.cfg.slot_policy == SlotPolicy::Adaptive, v << " adaptive");
        }
        ASSERT_EQ(v1.size(), static_cast<size_t>(5), "Exp1 five configurations");
        ASSERT(sA.count("500") && sA.count("10000"), "Exp1 sweep spans 500-10000");
        ASSERT_EQ(nB, 15, "Exp1 B: 5 variants x {25,50,75}%");
        // Exp2
        auto p2 = experimentPoints(2, o);
        std::set<int> fog;
        for (auto& p : p2) {
            fog.insert(p.cfg.num_fog_nodes);
            ASSERT(p.cfg.num_sensors == 100 * p.cfg.num_fog_nodes, "Exp2 100 sensors/node");
            ASSERT(p.cfg.burst_from_epoch == 12 && p.cfg.burst_multiplier == 1.5, "Exp2 50% burst from epoch 12");
            ASSERT(p.cfg.degrade_from_epoch == 21 && p.cfg.degrade_node_fraction == 0.2, "Exp2 20% degraded from 21");
        }
        ASSERT(*fog.begin() == 5 && *fog.rbegin() == 100, "Exp2 nodes 5-100");
        ASSERT_EQ(p2.size(), fog.size() * 6, "Exp2 PLOSHA, Reactive, NoRisk, Ref22, Ref37, Ref38");
        std::set<Scheduler> sch;
        for (auto& p : p2) sch.insert(p.cfg.scheduler);
        ASSERT(sch.count(Scheduler::Ref22) && sch.count(Scheduler::Ref37) && sch.count(Scheduler::Ref38),
               "Exp2 includes the scheduling baselines of [22], [37], [38]");
        // Exp3
        auto p3 = experimentPoints(3, o);
        std::set<int> fails;
        int a3 = 0, b3 = 0;
        for (auto& p : p3) {
            if (label(p, "scenario") == "A") {
                a3++;
                fails.insert(p.cfg.failures_per_epoch);
                ASSERT(p.cfg.num_sensors == 5000 && p.cfg.num_fog_nodes == 50 && p.cfg.failure_fraction == 0.5,
                       "Exp3 A 5000/50 at mid-epoch");
            } else {
                b3++;
                ASSERT(p.cfg.num_fog_nodes == 10 && p.cfg.failures_per_epoch == 1, "Exp3 B single failure of ten");
            }
        }
        ASSERT(*fails.begin() == 1 && *fails.rbegin() == 10 && fails.size() == 10, "Exp3 1-10 failures (2-20%)");
        ASSERT_EQ(a3, 10 * 6 * 2, "Exp3 A: 10 x (3 variants + Ref24/37/38) x retransmission on/off");
        ASSERT_EQ(b3, 3 * 6 * 2, "Exp3 B: 3 timings x 6 schemes x retransmission on/off");
        std::set<Recovery> rec;
        for (auto& p : p3) rec.insert(p.cfg.recovery);
        ASSERT_EQ(rec.size(), static_cast<size_t>(4), "Exp3 includes the recovery baselines of [24], [37], [38]");
        // Exp4
        auto p4 = experimentPoints(4, o);
        std::set<std::string> conds;
        std::set<int> ms;
        for (auto& p : p4) {
            conds.insert(label(p, "condition"));
            if (p.variant() == "fixed") ms.insert(p.cfg.fixed_m);
            ASSERT(p.cfg.dmc, "Exp4 identical DMC");
        }
        ASSERT_EQ(conds.size(), static_cast<size_t>(5), "Exp4 five operating conditions");
        ASSERT(ms.size() == 20 && *ms.begin() == 1 && *ms.rbegin() == 20, "Exp4 fixed m 1..20 (oracle uses 1..16)");
        for (int m : {1, 2, 4, 8, 12, 16}) ASSERT(ms.count(m), "Exp4 includes Fixed m = " << m);
        // Exp5
        auto p5 = experimentPoints(5, o);
        for (auto& p : p5)
            if (label(p, "scenario") == "B")
                ASSERT(p.cfg.num_fog_nodes == 50 && p.cfg.failures_per_epoch >= 1 && p.cfg.failures_per_epoch <= 10,
                       "Exp5 recovery traffic at 50 nodes, 2-20%");
        // Exp6
        auto p6 = experimentPoints(6, o);
        for (auto& p : p6)
            ASSERT(p.cfg.num_sensors == 5000 && p.cfg.num_fog_nodes == 50 && p.cfg.disruption_fraction > 0,
                   "Exp6 5000/50 with disruptions");
        ASSERT_EQ(p6.size(), static_cast<size_t>(60), "Exp6 (3 variants + Ref24/37/38) x 10 failure ratios");
        // Variant filter
        CliOptions f = o;
        f.variant = "full_plosha";
        for (auto& p : experimentPoints(1, f)) ASSERT(p.variant() == "full_plosha", "--variant filters points");
    }
    TEST_RESULT();
}
