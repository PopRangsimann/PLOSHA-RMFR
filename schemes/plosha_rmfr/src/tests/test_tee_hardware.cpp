// T8: Verify teeTransform() runs inside a real SGX hardware enclave.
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
//   3. teeTransform(AES-decrypt + Paillier-encrypt) executes correctly inside
//      the enclave, producing a decryptable ciphertext

#include "../crypto_wrapper.hpp"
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
    // [3] teeTransform executes correctly inside the enclave
    // ---------------------------------------------------------
    TEST_SECTION("teeTransform() runs and produces correct ciphertext inside enclave");
    {
        CryptoWrapper crypto;
        crypto.generatePaillierKeys();

        // Known plaintext
        const uint32_t PLAINTEXT = 0xDEADBEEFu;
        uint8_t plain_bytes[sizeof(uint32_t)];
        std::memcpy(plain_bytes, &PLAINTEXT, sizeof(uint32_t));

        // Sensor side: AES-GCM encrypt
        auto aes_key = crypto.generateAESKey();
        AESCiphertext aes_ct = crypto.aesEncrypt(aes_key, plain_bytes, sizeof(uint32_t));

        // TEE boundary: AES-GCM decrypt → Paillier encrypt
        // This is the exact path the benchmark uses for every sensor reading.
        PaillierCiphertext pct = crypto.teeTransform(aes_key, aes_ct);

        // Verify by decrypting the Paillier ciphertext
        uint64_t recovered = crypto.paillierDecrypt(pct);
        ASSERT_EQ(recovered, (uint64_t)PLAINTEXT,
                  "teeTransform plaintext round-trips correctly inside enclave");

        // Paillier is randomized: a second encryption of the same value must
        // differ in ciphertext (proves crypto is live, not a stub returning zeros)
        PaillierCiphertext pct2 = crypto.teeTransform(aes_key, aes_ct);
        ASSERT(BN_cmp(pct.value, pct2.value) != 0,
               "two teeTransform ciphertexts differ (Paillier randomness live inside enclave)");

        std::cout << "  info: teeTransform decrypts to 0x" << std::hex << recovered
                  << std::dec << " (== 0xdeadbeef)\n";
    }

    TEST_RESULT();
}
