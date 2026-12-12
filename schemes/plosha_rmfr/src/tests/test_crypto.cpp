// T3: cryptographic layer (Phase I/III): Paillier with g = n+1 and fresh BPV
// randomness, homomorphic aggregation, AES-256-GCM with AAD, nonce layout,
// HMAC-SHA256 (RFC 4231 vector), ECDSA signatures.

#include "../config.hpp"
#include "../crypto.hpp"
#include "assert.hpp"

#include <openssl/bn.h>

#include <random>
#include <set>
#include <string>

using namespace plosha;

static std::string bnHex(const BIGNUM* b) {
    char* s = BN_bn2hex(b);
    std::string r(s);
    OPENSSL_free(s);
    return r;
}

int main() {
    TEST_SECTION("Paillier g = n + 1, 2048-bit, BPV blinding");
    PaillierKeyPair kp(2048, 256, 16);
    PaillierOps ops(kp.pub());
    ASSERT_EQ(kp.pub().bits(), 2048, "modulus is 2048 bits");
    ASSERT_EQ(kp.pub().ciphertextBytes(), static_cast<size_t>(512), "ciphertext in Z_{n^2} is 512 bytes");
    std::mt19937_64 rng(3);
    int wrong = 0;
    for (int i = 0; i < 200; ++i) {
        const uint64_t m = rng() % 65536;
        BnPtr c = ops.encrypt(m);
        if (kp.decrypt(c.get()) != m) wrong++;
    }
    ASSERT_EQ(wrong, 0, "Dec(Enc(m)) = m for 200 random readings");
    {
        // Fresh randomness: 300 encryptions of the same value are all distinct.
        std::set<std::string> seen;
        for (int i = 0; i < 300; ++i) seen.insert(bnHex(ops.encrypt(42).get()));
        ASSERT_EQ(seen.size(), static_cast<size_t>(300), "300 encryptions of 42 are pairwise distinct");
        // And not the deterministic (1 + m n) value.
        BnPtr det = bnNew(), mm = bnNew();
        BN_set_word(mm.get(), 42);
        BN_CTX* ctx = BN_CTX_new();
        BN_mul(det.get(), mm.get(), kp.pub().n(), ctx);
        BN_add_word(det.get(), 1);
        BN_CTX_free(ctx);
        ASSERT(!seen.count(bnHex(det.get())), "ciphertext is blinded (not 1 + m n)");
    }
    {
        // Homomorphic aggregation: Dec(prod C) = sum d.
        BnPtr acc = ops.identity();
        uint64_t sum = 0;
        for (int i = 0; i < 500; ++i) {
            const uint64_t m = rng() % 65536;
            sum += m;
            BnPtr c = ops.encrypt(m);
            ops.mulInto(acc.get(), c.get());
        }
        ASSERT_EQ(kp.decrypt(acc.get()), sum, "Dec(prod of 500 ciphertexts) = sum of readings");
        ASSERT_EQ(kp.decrypt(ops.identity().get()), static_cast<uint64_t>(0), "identity decrypts to 0");
    }

    TEST_SECTION("Plaintext range |E| d_max < n_P (tex 686-696, 2625-2634)");
    {
        ASSERT(kp.pub().sumFits(1000000, D_MAX), "[RANGE] 10^6 reports of d_max fit a 2048-bit n_P");
        PaillierKeyPair small(96, 16, 4);
        ASSERT(small.pub().sumFits(1ULL << 40, 1ULL << 40), "[RANGE] 2^80 < n_P (96-bit key) is admitted");
        ASSERT(!small.pub().sumFits(1ULL << 63, 1ULL << 63), "[RANGE] 2^126 >= n_P (96-bit key) is refused");
        const Bytes b = {1, 2, 3, 4, 5};
        ASSERT_EQ(getU32(b, 1), 0x05040302u, "[RANGE] getU32 reads little-endian");
        bool threw = false;
        try { getU32(b, 2); } catch (const std::out_of_range&) { threw = true; }
        ASSERT(threw, "[RANGE] getU32 past the end throws");
    }

    TEST_SECTION("AES-256-GCM with AAD and nonce = prefix(32) || counter(64)");
    {
        auto n = makeNonce(0x01020304u, 0x1122334455667788ULL);
        const uint8_t want[12] = {1, 2, 3, 4, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
        ASSERT(std::memcmp(n.data(), want, 12) == 0, "nonce layout is prefix || counter, big-endian");
        Bytes key = randomBytes(32), aad = {1, 2, 3}, pt = {9, 8, 7, 6};
        Bytes ct = aeadEncrypt(key, n, aad, pt);
        ASSERT_EQ(ct.size(), pt.size() + kGcmTagBytes, "ciphertext || 16-byte tag");
        Bytes out;
        ASSERT(aeadDecrypt(key, n, aad, ct, out) && out == pt, "decrypts with the right key, nonce, AAD");
        Bytes bad_aad = {1, 2, 4};
        ASSERT(!aeadDecrypt(key, n, bad_aad, ct, out), "wrong AAD (context) rejected");
        Bytes t = ct;
        t[0] ^= 1;
        ASSERT(!aeadDecrypt(key, n, aad, t, out), "tampered ciphertext rejected");
        auto n2 = makeNonce(0x01020304u, 0x1122334455667789ULL);
        ASSERT(!aeadDecrypt(key, n2, aad, ct, out), "wrong nonce rejected");
        ASSERT(!aeadDecrypt(randomBytes(32), n, aad, ct, out), "wrong key rejected");
    }

    TEST_SECTION("HMAC-SHA256 (RFC 4231 test case 2)");
    {
        Bytes key = {'J', 'e', 'f', 'e'};
        std::string m = "what do ya want for nothing?";
        auto tag = hmacSha256(key, Bytes(m.begin(), m.end()));
        const uint8_t want[32] = {0x5b, 0xdc, 0xc1, 0x46, 0xbf, 0x60, 0x75, 0x4e, 0x6a, 0x04, 0x24,
                                  0x26, 0x08, 0x95, 0x75, 0xc7, 0x5a, 0x00, 0x3f, 0x08, 0x9d, 0x27,
                                  0x39, 0x83, 0x9d, 0xec, 0x58, 0xb9, 0x64, 0xec, 0x38, 0x43};
        ASSERT(constantTimeEqual(tag.data(), want, 32), "matches RFC 4231 vector");
        ASSERT(!constantTimeEqual(tag.data(), want + 1, 31), "constantTimeEqual detects a difference");
    }

    TEST_SECTION("ECDSA P-256 signatures and attestation certificate");
    {
        SigningKey k;
        Bytes msg = {1, 2, 3, 4};
        Bytes sig = k.sign(msg);
        ASSERT(verifySignature(k.pkey(), msg, sig), "valid signature verifies");
        Bytes m2 = msg;
        m2[0] ^= 1;
        ASSERT(!verifySignature(k.pkey(), m2, sig), "modified message rejected");
        SigningKey other;
        ASSERT(!verifySignature(other.pkey(), msg, sig), "other key rejected");
        bool fixed = true;
        for (int i = 0; i < 200; ++i) fixed = fixed && k.sign(msg).size() == kSigBytes;
        ASSERT(fixed, "200 signatures are all 64 bytes (r || s, independent of the nonce)");
        Bytes bad = sig;
        bad[63] ^= 1;
        ASSERT(!verifySignature(k.pkey(), msg, bad), "flipped bit in s rejected");
        ASSERT(!verifySignature(k.pkey(), msg, Bytes(sig.begin(), sig.end() - 1)), "truncated signature rejected");
        // Operation counters (they drive the simulated clock).
        const OpCounts o0 = threadOps();
        (void)k.sign(msg);
        (void)verifySignature(k.pkey(), msg, sig);
        const OpCounts d = threadOps() - o0;
        ASSERT(d.calls[kOpSign] == 1 && d.calls[kOpVerify] == 1 && d.bytes[kOpSign] == msg.size(),
               "sign/verify counted once each, with message bytes");
        ASSERT_EQ(d.totalCalls(), static_cast<uint64_t>(2), "nothing else counted");
        // A part of a measurement (Ref22 training inside a decision) is
        // removed by operation counts, never by subtracting milliseconds,
        // so a charge can not go negative; a larger subtrahend is an error.
        OpCounts part = d;
        part.calls[kOpVerify] = 0;
        part.bytes[kOpVerify] = 0;
        const OpCounts rest = d - part;
        ASSERT(rest.calls[kOpVerify] == 1 && rest.calls[kOpSign] == 0, "[OPS] part removed by operation counts");
        OpCounts sum = part;
        sum += rest;
        ASSERT(sum.calls[kOpSign] == d.calls[kOpSign] && sum.calls[kOpVerify] == d.calls[kOpVerify] &&
                   sum.bytes[kOpSign] == d.bytes[kOpSign],
               "[OPS] part + rest = whole");
        bool threw = false;
        try { (void)(part - d); } catch (const std::logic_error&) { threw = true; }
        ASSERT(threw, "[OPS] negative operation count difference refused");
        Bytes cert = attestationKey().sign(k.publicKeyDER());
        ASSERT(verifySignature(attestationKey().pkey(), k.publicKeyDER(), cert), "node key certified by attestation key");
        ASSERT(!attestationKeyDER().empty(), "attestation key DER exported for TEE binding");
    }
    TEST_RESULT();
}
