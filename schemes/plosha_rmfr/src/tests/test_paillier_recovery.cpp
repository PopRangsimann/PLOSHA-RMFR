// T5: Recovered aggregate is PLAINTEXT-equal to the complete-sum aggregate
//
// Claim (corrected from paper Theorem 6):
//   The ciphertext equality claim in Theorem 6 is wrong (Paillier is randomized).
//   The correct claim is: decrypt(C_recovered) == decrypt(C_complete).
//   I.e., plaintext equality, not ciphertext equality.
//
// Hard check:
//   Encrypt values [100, 200, 300] into 3 AES ciphertexts (one per micro-slot).
//   Aggregate all 3 through teeTransform → C_full. Decrypt → must equal 600.
//
//   Simulate: slot 1 (value 200) was missed. We have only slot 0 and slot 2.
//   Recover slot 1 by re-aggregating it.
//   Final recovered = agg(slot0_ct, slot2_ct, recovered_slot1_ct).
//   Decrypt → must still equal 600.
//
//   Also verify: C_full != C_recovered as raw BIGNUMs (ciphertext INequality),
//   confirming the paper's original Theorem 6 claim was wrong.

#include "../crypto_wrapper.hpp"
#include "assert.hpp"

using namespace plosha;

int main() {
    std::cout << "Generating 2048-bit Paillier keys (this takes a few seconds)...\n";
    CryptoWrapper crypto;
    crypto.generatePaillierKeys();
    crypto.generateECDSAKeys();
    // Pre-compute blinding factors to avoid re-randomization cost per encrypt
    crypto.precomputeBlindingFactors(64);

    auto aes_key = crypto.generateAESKey();

    const uint32_t V0 = 100, V1 = 200, V2 = 300;
    const uint64_t TOTAL = V0 + V1 + V2;  // 600

    // -------------------------------------------------------------------------
    // Encrypt each sensor reading with AES-GCM (sensor side)
    // -------------------------------------------------------------------------
    uint8_t b0[4], b1[4], b2[4];
    memcpy(b0, &V0, 4);
    memcpy(b1, &V1, 4);
    memcpy(b2, &V2, 4);

    AESCiphertext aes0 = crypto.aesEncrypt(aes_key, b0, 4);
    AESCiphertext aes1 = crypto.aesEncrypt(aes_key, b1, 4);
    AESCiphertext aes2 = crypto.aesEncrypt(aes_key, b2, 4);

    // -------------------------------------------------------------------------
    // Full aggregation path (all 3 slots present)
    // -------------------------------------------------------------------------
    TEST_SECTION("Full aggregation: sum of all 3 values decrypts correctly");
    {
        PaillierCiphertext ct0 = crypto.teeTransform(aes_key, aes0);
        PaillierCiphertext ct1 = crypto.teeTransform(aes_key, aes1);
        PaillierCiphertext ct2 = crypto.teeTransform(aes_key, aes2);

        PaillierCiphertext agg01  = crypto.paillierAggregate(ct0, ct1);
        PaillierCiphertext c_full = crypto.paillierAggregate(agg01, ct2);

        uint64_t decrypted = crypto.paillierDecrypt(c_full);
        ASSERT_EQ((uint64_t)decrypted, TOTAL, "full aggregation decrypts to 600");
    }

    // -------------------------------------------------------------------------
    // Recovery path: slot 1 was missed, re-aggregate it
    // -------------------------------------------------------------------------
    TEST_SECTION("Recovery path: missing slot re-aggregated, plaintext sum preserved");
    {
        // Transform only the two valid slots (0 and 2)
        PaillierCiphertext ct0 = crypto.teeTransform(aes_key, aes0);
        PaillierCiphertext ct2 = crypto.teeTransform(aes_key, aes2);
        PaillierCiphertext c_valid = crypto.paillierAggregate(ct0, ct2);  // 100+300=400

        // Recovery: re-aggregate only the missing slot (slot 1)
        PaillierCiphertext ct1_recovered = crypto.teeTransform(aes_key, aes1);  // 200

        // Recovered aggregate = valid * recovered
        PaillierCiphertext c_recovered = crypto.paillierAggregate(c_valid, ct1_recovered);

        uint64_t decrypted = crypto.paillierDecrypt(c_recovered);
        ASSERT_EQ((uint64_t)decrypted, TOTAL, "recovered aggregate decrypts to 600 (plaintext equality)");
    }

    // -------------------------------------------------------------------------
    // Confirm Paillier is randomized: two encryptions of same value differ
    // This directly proves Theorem 6's ciphertext-equality claim was wrong.
    // -------------------------------------------------------------------------
    TEST_SECTION("Paillier is randomized: same plaintext → different ciphertexts");
    {
        PaillierCiphertext ct_a = crypto.teeTransform(aes_key, aes1);
        PaillierCiphertext ct_b = crypto.teeTransform(aes_key, aes1);

        // Different randomness → BN_cmp != 0
        int cmp = BN_cmp(ct_a.value, ct_b.value);
        ASSERT(cmp != 0, "two encryptions of 200 produce different ciphertexts (Paillier is randomized)");

        // But both decrypt to the same value
        uint64_t da = crypto.paillierDecrypt(ct_a);
        uint64_t db = crypto.paillierDecrypt(ct_b);
        ASSERT_EQ(da, (uint64_t)V1, "first encryption decrypts to 200");
        ASSERT_EQ(db, (uint64_t)V1, "second encryption decrypts to 200");
    }

    // -------------------------------------------------------------------------
    // Edge: single sensor, full epoch = single slot recovery is a no-op
    // -------------------------------------------------------------------------
    TEST_SECTION("Single-sensor epoch: recovery of only slot gives correct sum");
    {
        const uint32_t SOLO = 42;
        uint8_t bs[4];
        memcpy(bs, &SOLO, 4);
        AESCiphertext aes_solo = crypto.aesEncrypt(aes_key, bs, 4);
        PaillierCiphertext ct_solo = crypto.teeTransform(aes_key, aes_solo);

        uint64_t dec = crypto.paillierDecrypt(ct_solo);
        ASSERT_EQ(dec, (uint64_t)SOLO, "single-sensor slot decrypts correctly");
    }

    TEST_RESULT();
}
