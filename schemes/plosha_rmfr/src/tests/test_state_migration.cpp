// T4: State is preserved after fog-node failure
//
// Claim (paper Phase IV, Step 6):
//   "KRM constructs FSM_i(t) = (m*, C_{agg,i}, D_i, Φ_i, Rel_i)"
//   "Migrate FSM_i(t) to attested TEE of F_i*"
//
// Hard check:
//   1. getState() returns correct values even after setFailed(true).
//   2. assignedSensors() is preserved after failure.
//   3. micro-slot aggregates are preserved after failure (the values
//      executeRecovery migrates to the failover target).
//   4. setFailed does NOT wipe state (it only marks the node unavailable).

#include "../fog_node.hpp"
#include "../config.hpp"
#include "assert.hpp"
#include <openssl/bn.h>

using namespace plosha;

int main() {
    TEST_SECTION("FogState is preserved after setFailed");
    {
        FogNode node(/*fog_id=*/0, /*queue_capacity=*/100);

        // Drive state to known non-default values
        node.updateProcessingLatency(50.0);   // 50 ms out of 100 ms max → L_i = 0.5
        node.updateReliability(0.75);

        // Confirm state before failure
        FogState before = node.getState();
        ASSERT_NEAR(before.latency, 0.5, 0.01, "latency normalized correctly before failure");
        ASSERT_NEAR(before.reliability, 0.75, 1e-9, "reliability set correctly before failure");

        node.setFailed(true);
        ASSERT(node.isFailed(), "node correctly marked as failed");

        // State must still be accessible (executeRecovery reads it after setFailed)
        FogState after = node.getState();
        ASSERT_NEAR(after.latency,     before.latency,     1e-9, "latency preserved after failure");
        ASSERT_NEAR(after.reliability, before.reliability, 1e-9, "reliability preserved after failure");
    }

    TEST_SECTION("Assigned sensors preserved after failure");
    {
        FogNode node(0, 100);
        node.assignSensor(10);
        node.assignSensor(20);
        node.assignSensor(30);

        node.setFailed(true);

        const auto& sensors = node.assignedSensors();
        ASSERT_EQ((int)sensors.size(), 3, "all 3 sensors still listed after failure");
        ASSERT_EQ(sensors[0], 10, "sensor 10 preserved");
        ASSERT_EQ(sensors[1], 20, "sensor 20 preserved");
        ASSERT_EQ(sensors[2], 30, "sensor 30 preserved");
    }

    TEST_SECTION("Micro-slot aggregates preserved after failure");
    {
        FogNode node(0, 100);

        // Build 3 PaillierCiphertexts holding known values via raw BIGNUM.
        // We set BN values directly — no key generation needed for this structural test.
        std::vector<PaillierCiphertext> aggs(3);
        BN_set_word(aggs[0].value, 111);
        BN_set_word(aggs[1].value, 222);
        BN_set_word(aggs[2].value, 333);

        node.setMicroSlotAggregates(std::move(aggs));
        node.setFailed(true);

        const auto& stored = node.microSlotAggregates();
        ASSERT_EQ((int)stored.size(), 3, "3 micro-slot aggregates preserved after failure");
        ASSERT_EQ((int)BN_get_word(stored[0].value), 111, "aggregate[0] value preserved");
        ASSERT_EQ((int)BN_get_word(stored[1].value), 222, "aggregate[1] value preserved");
        ASSERT_EQ((int)BN_get_word(stored[2].value), 333, "aggregate[2] value preserved");
    }

    TEST_SECTION("byteSize() accounts for all ciphertext bytes");
    {
        // Verify PaillierCiphertext.byteSize() returns non-zero so communication
        // overhead in the FSM package is non-zero (reviewer flagged missing cost).
        PaillierCiphertext ct;
        BN_set_word(ct.value, 0xDEADBEEF);
        ASSERT(ct.byteSize() > 0, "PaillierCiphertext byteSize() > 0");
    }

    TEST_SECTION("removeSensor correctly shrinks sensor list");
    {
        FogNode node(0, 100);
        node.assignSensor(1);
        node.assignSensor(2);
        node.assignSensor(3);
        node.removeSensor(2);

        const auto& sensors = node.assignedSensors();
        ASSERT_EQ((int)sensors.size(), 2, "sensor list shrunk after remove");
        for (int sid : sensors) {
            ASSERT(sid != 2, "removed sensor 2 is gone");
        }
    }

    TEST_RESULT();
}
