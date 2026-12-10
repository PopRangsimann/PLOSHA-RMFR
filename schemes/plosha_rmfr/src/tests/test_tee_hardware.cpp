// T8: Verify report transform() runs inside a real SGX hardware enclave.
//
// This binary is meant to be launched ONLY via:
//   gramine-sgx test_tee_hardware
//
// It will exit(1) if run natively, because /dev/attestation does not exist
// outside Gramine-SGX.
//
// What it proves:
//   1. /dev/attestation is mounted → Gramine-SGX is active
//   2. /dev/attestation/my_target_info returns exactly 512 bytes of non-zero
//      TARGETINFO → real SGX hardware, not simulation
//   3. the report transformation (AES-GCM decrypt + Paillier encrypt) runs inside
//      the enclave, producing a decryptable ciphertext

#include "../crypto.hpp"
#include "../config.hpp"
#include "assert.hpp"

#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <unistd.h>
#include <sys/stat.h>

using namespace plosha;

// SGX TARGETINFO is exactly 512 bytes per the Intel SDM.
static constexpr size_t TARGETINFO_SIZE = 512;

int main() {
    std::cout << "========================================\n";
    std::cout << "  T8: Real TEE Hardware Verification\n";
    std::cout << "========================================\n\n";

    // ---------------------------------------------------------
    // [1] /dev/attestation directory must exist
    // ---------------------------------------------------------
    TEST_SECTION("/dev/attestation present (Gramine-SGX active)");
    {
        struct stat st;
        ASSERT(stat("/dev/attestation", &st) == 0,
               "/dev/attestation exists — Gramine-SGX is active");
        ASSERT(S_ISDIR(st.st_mode),
               "/dev/attestation is a directory");
    }

    // ---------------------------------------------------------
    // [2] my_target_info: exactly 512 bytes, not all zeros
    // ---------------------------------------------------------
    TEST_SECTION("my_target_info: 512 bytes of real SGX TARGETINFO");
    {
        int fd = open("/dev/attestation/my_target_info", O_RDONLY);
        ASSERT(fd >= 0, "open /dev/attestation/my_target_info succeeded");

        uint8_t buf[TARGETINFO_SIZE] = {};
        ssize_t n = read(fd, buf, TARGETINFO_SIZE);
        close(fd);

        ASSERT_EQ((size_t)n, TARGETINFO_SIZE,
                  "my_target_info returned exactly 512 bytes");

        // Real TARGETINFO has MRENCLAVE (32 bytes) starting at offset 0.
        // All-zero MRENCLAVE means the enclave measurement is missing —
        // only possible in a stub/simulation. Non-zero proves real hardware.
        bool all_zero = true;
        for (size_t i = 0; i < 32; ++i)
            if (buf[i] != 0) { all_zero = false; break; }
        ASSERT(!all_zero,
               "TARGETINFO MRENCLAVE (bytes 0-31) is non-zero (real SGX hardware measurement)");

        std::cout << "  info: MRENCLAVE (first 8 bytes): ";
        for (int i = 0; i < 8; ++i) std::cout << std::hex << (int)buf[i] << " ";
        std::cout << std::dec << "\n";
    }

    // ---------------------------------------------------------
    // [3] report transform executes correctly inside the enclave
    // ---------------------------------------------------------
    TEST_SECTION("report transform() runs and produces correct ciphertext inside enclave");
    {
        PaillierKeyPair kp(PAILLIER_KEY_BITS, 256, BPV_SUBSET_K);
        PaillierOps ops(kp.pub());

        // Sensor side: AES-256-GCM over a reading with context AAD.
        const uint32_t PLAINTEXT = 0xBEEFu;  // within [0, d_max]
        Bytes key = randomBytes(32), aad = {1, 2, 3, 4};
        auto nonce = makeNonce(1, 1);
        Bytes pt;
        putU32(pt, PLAINTEXT);
        Bytes ct = aeadEncrypt(key, nonce, aad, pt);

        // TEE boundary: AES-GCM decrypt -> Paillier encrypt (fresh randomness).
        auto transform = [&]() {
            Bytes out;
            if (!aeadDecrypt(key, nonce, aad, ct, out)) return BnPtr();
            uint32_t v = out[0] | (out[1] << 8) | (out[2] << 16) | (uint32_t(out[3]) << 24);
            return ops.encrypt(v);
        };
        BnPtr c1 = transform(), c2 = transform();
        ASSERT(c1 && c2, "AES-GCM authentication succeeded inside the enclave");
        const uint64_t recovered = kp.decrypt(c1.get());
        ASSERT_EQ(recovered, (uint64_t)PLAINTEXT, "transform round-trips inside the enclave");
        ASSERT(BN_cmp(c1.get(), c2.get()) != 0, "two transforms differ (fresh Paillier randomness)");
    }

    TEST_RESULT();
}
