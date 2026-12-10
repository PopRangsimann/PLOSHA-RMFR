#include "crypto.hpp"

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/x509.h>

#include <ctime>
#include <mutex>
#include <stdexcept>
#include <unordered_set>

namespace plosha {

double threadCpuMs() {
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

std::array<uint8_t, 32> sha256(const Bytes& data) {
    std::array<uint8_t, 32> out{};
    if (!SHA256(data.data(), data.size(), out.data()))
        throw std::runtime_error("SHA256 failed");
    return out;
}

Bytes randomBytes(size_t n) {
    Bytes b(n);
    if (n && RAND_bytes(b.data(), static_cast<int>(n)) != 1)
        throw std::runtime_error("RAND_bytes failed");
    return b;
}

BnPtr bnNew() {
    BIGNUM* b = BN_new();
    if (!b) throw std::bad_alloc();
    return BnPtr(b);
}

BnPtr bnDup(const BIGNUM* src) {
    BIGNUM* b = BN_dup(src);
    if (!b) throw std::bad_alloc();
    return BnPtr(b);
}

namespace {
struct CtxGuard {
    BN_CTX* c;
    CtxGuard() : c(BN_CTX_new()) { if (!c) throw std::bad_alloc(); }
    ~CtxGuard() { BN_CTX_free(c); }
};
void check(int ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}
} // namespace

// ---------------------------------------------------------------------------
// Paillier
// ---------------------------------------------------------------------------
PaillierKeyPair::PaillierKeyPair(int bits, int pool_size, int bpv_k) {
    if (bpv_k < 1 || pool_size < bpv_k)
        throw std::invalid_argument("invalid BPV parameters");
    CtxGuard g;
    p_ = bnNew(); q_ = bnNew();
    pub_.n_ = bnNew(); pub_.n2_ = bnNew();
    do {
        check(BN_generate_prime_ex(p_.get(), bits / 2, 0, nullptr, nullptr, nullptr), "prime p");
        check(BN_generate_prime_ex(q_.get(), bits / 2, 0, nullptr, nullptr, nullptr), "prime q");
        check(BN_mul(pub_.n_.get(), p_.get(), q_.get(), g.c), "n");
    } while (BN_cmp(p_.get(), q_.get()) == 0 || BN_num_bits(pub_.n_.get()) != bits);
    check(BN_sqr(pub_.n2_.get(), pub_.n_.get(), g.c), "n^2");

    p2_ = bnNew(); q2_ = bnNew();
    check(BN_sqr(p2_.get(), p_.get(), g.c), "p^2");
    check(BN_sqr(q2_.get(), q_.get(), g.c), "q^2");

    // h_p = L_p(g^(p-1) mod p^2)^-1 mod p with g = n + 1 (and same for q).
    auto makeH = [&](const BIGNUM* pr, const BIGNUM* pr2) {
        BnPtr gg = bnNew(), e = bnNew(), x = bnNew(), h = bnNew();
        check(BN_copy(gg.get(), pub_.n_.get()) != nullptr, "copy");
        check(BN_add_word(gg.get(), 1), "g");
        check(BN_copy(e.get(), pr) != nullptr, "copy");
        check(BN_sub_word(e.get(), 1), "p-1");
        check(BN_mod_exp(x.get(), gg.get(), e.get(), pr2, g.c), "g^(p-1)");
        check(BN_sub_word(x.get(), 1), "L");
        check(BN_div(x.get(), nullptr, x.get(), pr, g.c), "L");
        check(BN_mod_inverse(h.get(), x.get(), pr, g.c) != nullptr, "h inverse");
        return h;
    };
    hp_ = makeH(p_.get(), p2_.get());
    hq_ = makeH(q_.get(), q2_.get());
    q_inv_p_ = bnNew();
    check(BN_mod_inverse(q_inv_p_.get(), q_.get(), p_.get(), g.c) != nullptr, "q^-1");

    pub_.mont_ = BN_MONT_CTX_new();
    if (!pub_.mont_) throw std::bad_alloc();
    check(BN_MONT_CTX_set(pub_.mont_, pub_.n2_.get(), g.c), "mont ctx");

    // BPV pool: r_i uniform in Z_n^*, store Mont(r_i^n mod n^2).
    pub_.bpv_k_ = bpv_k;
    pub_.pool_.reserve(pool_size);
    BnPtr r = bnNew(), gcd = bnNew();
    for (int i = 0; i < pool_size; ++i) {
        do {
            check(BN_rand_range(r.get(), pub_.n_.get()), "rand r");
            check(BN_gcd(gcd.get(), r.get(), pub_.n_.get(), g.c), "gcd");
        } while (BN_is_zero(r.get()) || !BN_is_one(gcd.get()));
        BnPtr rn = bnNew();
        check(BN_mod_exp(rn.get(), r.get(), pub_.n_.get(), pub_.n2_.get(), g.c), "r^n");
        check(BN_to_montgomery(rn.get(), rn.get(), pub_.mont_, g.c), "to mont");
        pub_.pool_.push_back(std::move(rn));
    }
}

uint64_t PaillierKeyPair::decrypt(const BIGNUM* c) const {
    CtxGuard g;
    auto part = [&](const BIGNUM* pr, const BIGNUM* pr2, const BIGNUM* h) {
        BnPtr e = bnNew(), x = bnNew(), m = bnNew();
        check(BN_copy(e.get(), pr) != nullptr, "copy");
        check(BN_sub_word(e.get(), 1), "p-1");
        check(BN_mod_exp(x.get(), c, e.get(), pr2, g.c), "c^(p-1)");
        check(BN_sub_word(x.get(), 1), "L");
        check(BN_div(x.get(), nullptr, x.get(), pr, g.c), "L");
        check(BN_mod_mul(m.get(), x.get(), h, pr, g.c), "m_p");
        return m;
    };
    BnPtr mp = part(p_.get(), p2_.get(), hp_.get());
    BnPtr mq = part(q_.get(), q2_.get(), hq_.get());
    // m = mq + q * ((mp - mq) * q^-1 mod p)
    BnPtr t = bnNew(), m = bnNew();
    check(BN_mod_sub(t.get(), mp.get(), mq.get(), p_.get(), g.c), "crt sub");
    check(BN_mod_mul(t.get(), t.get(), q_inv_p_.get(), p_.get(), g.c), "crt mul");
    check(BN_mul(m.get(), t.get(), q_.get(), g.c), "crt q");
    check(BN_add(m.get(), m.get(), mq.get()), "crt add");
    if (BN_num_bits(m.get()) > 64)
        throw std::runtime_error("Paillier plaintext exceeds 64 bits");
    uint64_t out = 0;
    unsigned char buf[8] = {0};
    int len = BN_bn2binpad(m.get(), buf, 8);
    check(len == 8, "bn2bin");
    for (int i = 0; i < 8; ++i) out = (out << 8) | buf[i];
    return out;
}

PaillierOps::PaillierOps(const PaillierPublic& pub) : pub_(pub), ctx_(BN_CTX_new()) {
    if (!ctx_) throw std::bad_alloc();
}
PaillierOps::~PaillierOps() { BN_CTX_free(ctx_); }

BnPtr PaillierOps::identity() const {
    BnPtr one = bnNew();
    check(BN_one(one.get()), "one");
    return one;
}

BnPtr PaillierOps::encrypt(uint64_t m) {
    // (1 + n)^m = 1 + m n  (mod n^2)
    BnPtr c = bnNew(), mm = bnNew();
    check(BN_set_word(mm.get(), m), "set m");
    check(BN_mul(c.get(), mm.get(), pub_.n(), ctx_), "m n");
    check(BN_add_word(c.get(), 1), "1 + m n");
    check(BN_nnmod(c.get(), c.get(), pub_.n2(), ctx_), "mod n^2");
    // Fresh BPV subset: bpv_k distinct pool indices from the CSPRNG.
    const size_t P = pub_.poolSize();
    const int k = pub_.bpvK();
    std::unordered_set<uint32_t> used;
    used.reserve(k * 2);
    while (static_cast<int>(used.size()) < k) {
        uint32_t idx;
        check(RAND_bytes(reinterpret_cast<unsigned char*>(&idx), sizeof(idx)) == 1, "rand idx");
        // Rejection sampling for an unbiased index.
        const uint32_t limit = UINT32_MAX - (UINT32_MAX % P);
        if (idx >= limit) continue;
        used.insert(idx % P);
    }
    // Montgomery domain: Mont(a) * Mont(b) -> Mont(ab); multiplying the plain
    // value by Mont(b) yields plain(a*b), so c stays in normal form.
    for (uint32_t i : used)
        check(BN_mod_mul_montgomery(c.get(), c.get(), pub_.poolEntryMont(i), pub_.mont(), ctx_),
              "blind");
    return c;
}

void PaillierOps::mulInto(BIGNUM* acc, const BIGNUM* c) {
    check(BN_mod_mul(acc, acc, c, pub_.n2(), ctx_), "aggregate");
}

// ---------------------------------------------------------------------------
// AEAD / HMAC
// ---------------------------------------------------------------------------
std::array<uint8_t, kNonceBytes> makeNonce(uint32_t prefix, uint64_t counter) {
    std::array<uint8_t, kNonceBytes> n{};
    for (int i = 0; i < 4; ++i) n[i] = static_cast<uint8_t>(prefix >> (24 - 8 * i));
    for (int i = 0; i < 8; ++i) n[4 + i] = static_cast<uint8_t>(counter >> (56 - 8 * i));
    return n;
}

Bytes aeadEncrypt(const Bytes& key, const std::array<uint8_t, kNonceBytes>& nonce,
                  const Bytes& aad, const Bytes& pt) {
    if (key.size() != 32) throw std::invalid_argument("AES-256 key must be 32 bytes");
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) throw std::bad_alloc();
    Bytes out(pt.size() + kGcmTagBytes);
    int len = 0, ok = 1;
    ok &= EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr);
    ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, kNonceBytes, nullptr);
    ok &= EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data());
    if (!aad.empty()) ok &= EVP_EncryptUpdate(ctx, nullptr, &len, aad.data(), aad.size());
    ok &= EVP_EncryptUpdate(ctx, out.data(), &len, pt.data(), pt.size());
    int fin = 0;
    ok &= EVP_EncryptFinal_ex(ctx, out.data() + len, &fin);
    ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, kGcmTagBytes, out.data() + pt.size());
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) throw std::runtime_error("AES-GCM encrypt failed");
    return out;
}

bool aeadDecrypt(const Bytes& key, const std::array<uint8_t, kNonceBytes>& nonce,
                 const Bytes& aad, const Bytes& ct, Bytes& pt) {
    if (key.size() != 32 || ct.size() < kGcmTagBytes) return false;
    const size_t n = ct.size() - kGcmTagBytes;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) throw std::bad_alloc();
    pt.assign(n, 0);
    int len = 0, ok = 1;
    ok &= EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr);
    ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, kNonceBytes, nullptr);
    ok &= EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data());
    if (!aad.empty()) ok &= EVP_DecryptUpdate(ctx, nullptr, &len, aad.data(), aad.size());
    ok &= EVP_DecryptUpdate(ctx, pt.data(), &len, ct.data(), n);
    ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, kGcmTagBytes,
                              const_cast<uint8_t*>(ct.data() + n));
    int fin = 0;
    int fin_ok = (ok == 1) ? EVP_DecryptFinal_ex(ctx, pt.data() + len, &fin) : 0;
    EVP_CIPHER_CTX_free(ctx);
    if (fin_ok != 1) { pt.clear(); return false; }
    return true;
}

std::array<uint8_t, kHmacBytes> hmacSha256(const Bytes& key, const Bytes& msg) {
    std::array<uint8_t, kHmacBytes> out{};
    unsigned int len = 0;
    if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), msg.data(),
              msg.size(), out.data(), &len) || len != kHmacBytes)
        throw std::runtime_error("HMAC failed");
    return out;
}

bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t n) {
    return CRYPTO_memcmp(a, b, n) == 0;
}

// ---------------------------------------------------------------------------
// ECDSA
// ---------------------------------------------------------------------------
SigningKey::SigningKey() {
    pkey_ = EVP_EC_gen("P-256");
    if (!pkey_) throw std::runtime_error("EC keygen failed");
}
SigningKey::~SigningKey() { EVP_PKEY_free(pkey_); }

Bytes SigningKey::sign(const Bytes& msg) const {
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    if (!md) throw std::bad_alloc();
    size_t len = 0;
    int ok = EVP_DigestSignInit(md, nullptr, EVP_sha256(), nullptr, pkey_) == 1 &&
             EVP_DigestSign(md, nullptr, &len, msg.data(), msg.size()) == 1;
    Bytes sig(len);
    ok = ok && EVP_DigestSign(md, sig.data(), &len, msg.data(), msg.size()) == 1;
    EVP_MD_CTX_free(md);
    if (!ok) throw std::runtime_error("ECDSA sign failed");
    sig.resize(len);
    return sig;
}

Bytes SigningKey::publicKeyDER() const {
    int len = i2d_PUBKEY(pkey_, nullptr);
    if (len <= 0) throw std::runtime_error("i2d_PUBKEY failed");
    Bytes out(len);
    unsigned char* p = out.data();
    i2d_PUBKEY(pkey_, &p);
    return out;
}

bool verifySignature(EVP_PKEY* pub, const Bytes& msg, const Bytes& sig) {
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    if (!md) throw std::bad_alloc();
    bool ok = EVP_DigestVerifyInit(md, nullptr, EVP_sha256(), nullptr, pub) == 1 &&
              EVP_DigestVerify(md, sig.data(), sig.size(), msg.data(), msg.size()) == 1;
    EVP_MD_CTX_free(md);
    return ok;
}

const SigningKey& attestationKey() {
    static SigningKey key;
    return key;
}

Bytes attestationKeyDER() { return attestationKey().publicKeyDER(); }

// ---------------------------------------------------------------------------
// Serialization
// ---------------------------------------------------------------------------
void putU8(Bytes& b, uint8_t v) { b.push_back(v); }
void putU32(Bytes& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void putU64(Bytes& b, uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void putBytes(Bytes& b, const Bytes& v) {
    putU32(b, static_cast<uint32_t>(v.size()));
    b.insert(b.end(), v.begin(), v.end());
}
void putBn(Bytes& b, const BIGNUM* v, size_t width) {
    size_t off = b.size();
    b.resize(off + width);
    if (BN_bn2binpad(v, b.data() + off, static_cast<int>(width)) != static_cast<int>(width))
        throw std::runtime_error("BIGNUM wider than field");
}

} // namespace plosha
