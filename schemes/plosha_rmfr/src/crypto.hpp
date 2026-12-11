#ifndef PLOSHA_CRYPTO_HPP
#define PLOSHA_CRYPTO_HPP

// Cryptographic primitives used by PLOSHA-RMFR (paper Phase I-V):
//   - Paillier with g = n + 1 (2048-bit modulus), fresh blinding per
//     encryption via the Boyko-Peinado-Venkatesan (BPV) subset-product
//     generator over a precomputed pool of r^n mod n^2 values.
//   - AES-256-GCM with 96-bit nonce = prefix(32) || counter(64) and
//     associated data a_rid (paper Eq. nonce-construction).
//   - HMAC-SHA256 per-sensor report tags (paper Eq. sensor-authentication).
//   - ECDSA P-256 / SHA-256 signatures for enclave and KRM keys.

#include <openssl/bn.h>
#include <openssl/evp.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace plosha {

using Bytes = std::vector<uint8_t>;

// CPU time of the calling thread, in milliseconds.
double threadCpuMs();

// ---------------------------------------------------------------------------
// Operation counting and the calibrated cost model
// ---------------------------------------------------------------------------
// Every primitive below increments a per-thread counter (calls and processed
// bytes). A CostModel, measured once before evaluation, turns a difference of
// counters into CPU milliseconds. The simulator charges service time from the
// model, so a run's simulated clock depends only on its seed and the
// calibration file, not on scheduling noise of the host.
enum Op : int {
    kOpPaillierEnc = 0, kOpPaillierMul, kOpPaillierDec, kOpAeadEnc, kOpAeadDec,
    kOpHmac, kOpSha256, kOpSign, kOpVerify, kOpKeyGen, kOpRandom,
    kOpFlop,  // one double multiply-add (scheduler prediction and model inference/training)
    kOpCount
};
const char* opName(int op);
// Counts n floating-point multiply-adds on the calling thread.
void countFlops(uint64_t n);

struct OpCounts {
    uint64_t calls[kOpCount] = {};
    uint64_t bytes[kOpCount] = {};
    OpCounts operator-(const OpCounts& o) const;  // throws if o exceeds *this in any counter
    OpCounts& operator+=(const OpCounts& o);
    uint64_t totalCalls() const;
};
// Counters of the calling thread (monotone).
const OpCounts& threadOps();

struct CostModel {
    double call_ms[kOpCount] = {};  // fixed cost per call
    double byte_ms[kOpCount] = {};  // marginal cost per processed byte
    double ms(const OpCounts& delta) const;
    bool valid() const;             // every call cost > 0, byte costs >= 0
};

// Times each primitive (medians over repetitions, linear fit in message size).
CostModel measureCostModel(const class PaillierKeyPair& kp);

// SHA-256 of data.
std::array<uint8_t, 32> sha256(const Bytes& data);

// Cryptographically secure random bytes (throws on failure).
Bytes randomBytes(size_t n);

// ---------------------------------------------------------------------------
// Paillier
// ---------------------------------------------------------------------------
struct BnFree { void operator()(BIGNUM* b) const { BN_clear_free(b); } };
using BnPtr = std::unique_ptr<BIGNUM, BnFree>;
BnPtr bnNew();
BnPtr bnDup(const BIGNUM* b);

// Public key plus the shared BPV pool. Read-only after construction, so one
// instance is shared by all worker threads.
class PaillierPublic {
public:
    const BIGNUM* n() const { return n_.get(); }
    const BIGNUM* n2() const { return n2_.get(); }
    int bits() const { return BN_num_bits(n_.get()); }
    size_t poolSize() const { return pool_.size(); }
    int bpvK() const { return bpv_k_; }
    // Pool entry in Montgomery form for n^2.
    const BIGNUM* poolEntryMont(size_t i) const { return pool_[i].get(); }
    BN_MONT_CTX* mont() const { return mont_; }
    size_t ciphertextBytes() const { return (BN_num_bits(n2_.get()) + 7) / 8; }
    // |E| d_max < n_P (tex 686-696, 2625-2634): the epoch sum cannot wrap modulo n.
    bool sumFits(uint64_t reports, uint64_t d_max) const;

private:
    friend class PaillierKeyPair;
    PaillierPublic() = default;
    ~PaillierPublic() { BN_MONT_CTX_free(mont_); }
    PaillierPublic(const PaillierPublic&) = delete;
    PaillierPublic& operator=(const PaillierPublic&) = delete;
    BnPtr n_, n2_;
    std::vector<BnPtr> pool_;  // Mont(r_i^n mod n^2), r_i uniform in Z_n^*
    int bpv_k_ = 0;
    BN_MONT_CTX* mont_ = nullptr;
};

class PaillierKeyPair {
public:
    // bits: modulus size. pool_size / bpv_k: BPV parameters; the number of
    // distinct blinding products is C(pool_size, bpv_k).
    PaillierKeyPair(int bits, int pool_size, int bpv_k);
    const PaillierPublic& pub() const { return pub_; }
    // Decrypt with CRT. Thread-safe (uses a local BN_CTX).
    uint64_t decrypt(const BIGNUM* c) const;

private:
    PaillierPublic pub_;
    BnPtr p_, q_, p2_, q2_, hp_, hq_, q_inv_p_;
};

// Per-thread Paillier operations (owns a BN_CTX).
class PaillierOps {
public:
    explicit PaillierOps(const PaillierPublic& pub);
    ~PaillierOps();
    PaillierOps(const PaillierOps&) = delete;
    PaillierOps& operator=(const PaillierOps&) = delete;

    // C = (1 + m n) * prod_{i in S} pool_i  mod n^2, S a fresh random
    // bpv_k-subset of the pool.
    BnPtr encrypt(uint64_t m);
    // Multiplicative identity, i.e. an encryption of 0 with r = 1.
    BnPtr identity() const;
    // acc <- acc * c mod n^2
    void mulInto(BIGNUM* acc, const BIGNUM* c);
    const PaillierPublic& pub() const { return pub_; }

private:
    const PaillierPublic& pub_;
    BN_CTX* ctx_;
};

// ---------------------------------------------------------------------------
// AES-256-GCM and HMAC-SHA256
// ---------------------------------------------------------------------------
constexpr size_t kGcmTagBytes = 16;
constexpr size_t kNonceBytes = 12;
constexpr size_t kHmacBytes = 32;

std::array<uint8_t, kNonceBytes> makeNonce(uint32_t prefix, uint64_t counter);
// Returns ciphertext || tag. Throws on failure.
Bytes aeadEncrypt(const Bytes& key, const std::array<uint8_t, kNonceBytes>& nonce,
                  const Bytes& aad, const Bytes& plaintext);
// Returns false if authentication fails.
bool aeadDecrypt(const Bytes& key, const std::array<uint8_t, kNonceBytes>& nonce,
                 const Bytes& aad, const Bytes& ct_and_tag, Bytes& plaintext);
std::array<uint8_t, kHmacBytes> hmacSha256(const Bytes& key, const Bytes& msg);
bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t n);

// ---------------------------------------------------------------------------
// ECDSA P-256
// ---------------------------------------------------------------------------
constexpr size_t kSigBytes = 64;  // P-256 signature, IEEE P1363 r || s

class SigningKey {
public:
    SigningKey();  // fresh P-256 key
    ~SigningKey();
    SigningKey(const SigningKey&) = delete;
    SigningKey& operator=(const SigningKey&) = delete;
    Bytes sign(const Bytes& msg) const;  // r || s (64 bytes) over SHA-256(msg)
    Bytes publicKeyDER() const;
    EVP_PKEY* pkey() const { return pkey_; }

private:
    EVP_PKEY* pkey_ = nullptr;
};

bool verifySignature(EVP_PKEY* pub, const Bytes& msg, const Bytes& sig);

// Process-level attestation key. Per-node enclave keys are certified under
// it (the KRM registers pk_Fi only after checking that certificate). A TEE
// port binds attestationKeyDER() into its hardware attestation report.
const SigningKey& attestationKey();
Bytes attestationKeyDER();

// Little-endian serialization helpers for authenticated structures.
void putU8(Bytes& b, uint8_t v);
void putU32(Bytes& b, uint32_t v);
void putU64(Bytes& b, uint64_t v);
uint32_t getU32(const Bytes& b, size_t off);  // throws if out of range
uint64_t getU64(const Bytes& b, size_t off);  // throws if out of range
void putBytes(Bytes& b, const Bytes& v);   // length-prefixed
void putBn(Bytes& b, const BIGNUM* v, size_t width);

} // namespace plosha

#endif // PLOSHA_CRYPTO_HPP
