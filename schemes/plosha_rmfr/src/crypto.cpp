#include "crypto.hpp"

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/x509.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <unordered_set>

namespace plosha {

double threadCpuMs() {
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

namespace {
thread_local OpCounts g_ops;
inline void count(Op op, size_t bytes = 0) {
    g_ops.calls[op]++;
    g_ops.bytes[op] += bytes;
}
}  // namespace

const char* opName(int op) {
    static const char* names[kOpCount] = {"paillier_enc", "paillier_mul", "paillier_dec",
                                          "aead_enc",     "aead_dec",     "hmac",
                                          "sha256",       "sign",         "verify",
                                          "keygen",       "random",       "flop"};
    if (op < 0 || op >= kOpCount) throw std::out_of_range("op");
    return names[op];
}
void countFlops(uint64_t n) { g_ops.calls[kOpFlop] += n; }
OpCounts OpCounts::operator-(const OpCounts& o) const {
    OpCounts d;
    for (int i = 0; i < kOpCount; ++i) {
        if (o.calls[i] > calls[i] || o.bytes[i] > bytes[i])
            throw std::logic_error("operation count difference would be negative");
        d.calls[i] = calls[i] - o.calls[i];
        d.bytes[i] = bytes[i] - o.bytes[i];
    }
    return d;
}
OpCounts& OpCounts::operator+=(const OpCounts& o) {
    for (int i = 0; i < kOpCount; ++i) {
        calls[i] += o.calls[i];
        bytes[i] += o.bytes[i];
    }
    return *this;
}
uint64_t OpCounts::totalCalls() const {
    uint64_t s = 0;
    for (int i = 0; i < kOpCount; ++i) s += calls[i];
    return s;
}
const OpCounts& threadOps() { return g_ops; }
double CostModel::ms(const OpCounts& d) const {
    double s = 0;
    for (int i = 0; i < kOpCount; ++i)
        s += d.calls[i] * call_ms[i] + d.bytes[i] * byte_ms[i];
    return s;
}
bool CostModel::valid() const {
    for (int i = 0; i < kOpCount; ++i)
        if (!(call_ms[i] > 0) || !(byte_ms[i] >= 0) || !std::isfinite(call_ms[i]) ||
            !std::isfinite(byte_ms[i]))
            return false;
    return true;
}

std::array<uint8_t, 32> sha256(const Bytes& data) {
    count(kOpSha256, data.size());
    std::array<uint8_t, 32> out{};
    if (!SHA256(data.data(), data.size(), out.data()))
        throw std::runtime_error("SHA256 failed");
    return out;
}

Bytes randomBytes(size_t n) {
    count(kOpRandom, n);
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
    count(kOpPaillierDec);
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
    count(kOpPaillierEnc);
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
    count(kOpPaillierMul);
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
    count(kOpAeadEnc, aad.size() + pt.size());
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
    count(kOpAeadDec, aad.size() + ct.size());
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
    count(kOpHmac, msg.size());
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
    count(kOpKeyGen);
    pkey_ = EVP_EC_gen("P-256");
    if (!pkey_) throw std::runtime_error("EC keygen failed");
}
SigningKey::~SigningKey() { EVP_PKEY_free(pkey_); }

Bytes SigningKey::sign(const Bytes& msg) const {
    count(kOpSign, msg.size());
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    if (!md) throw std::bad_alloc();
    size_t len = 0;
    int ok = EVP_DigestSignInit(md, nullptr, EVP_sha256(), nullptr, pkey_) == 1 &&
             EVP_DigestSign(md, nullptr, &len, msg.data(), msg.size()) == 1;
    Bytes der(len);
    ok = ok && EVP_DigestSign(md, der.data(), &len, msg.data(), msg.size()) == 1;
    EVP_MD_CTX_free(md);
    if (!ok) throw std::runtime_error("ECDSA sign failed");
    // Fixed-length r || s (IEEE P1363), so message sizes do not depend on
    // the random nonce of the signature (DER length varies by 1-2 bytes).
    const unsigned char* p = der.data();
    ECDSA_SIG* es = d2i_ECDSA_SIG(nullptr, &p, static_cast<long>(len));
    if (!es) throw std::runtime_error("ECDSA DER decode failed");
    Bytes sig(kSigBytes);
    const bool okr = BN_bn2binpad(ECDSA_SIG_get0_r(es), sig.data(), 32) == 32 &&
                     BN_bn2binpad(ECDSA_SIG_get0_s(es), sig.data() + 32, 32) == 32;
    ECDSA_SIG_free(es);
    if (!okr) throw std::runtime_error("ECDSA signature encoding failed");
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
    count(kOpVerify, msg.size());
    if (sig.size() != kSigBytes) return false;
    ECDSA_SIG* es = ECDSA_SIG_new();
    if (!es) throw std::bad_alloc();
    BIGNUM* r = BN_bin2bn(sig.data(), 32, nullptr);
    BIGNUM* s = BN_bin2bn(sig.data() + 32, 32, nullptr);
    if (!r || !s || ECDSA_SIG_set0(es, r, s) != 1) {
        BN_free(r);
        BN_free(s);
        ECDSA_SIG_free(es);
        throw std::bad_alloc();
    }
    unsigned char* der = nullptr;
    const int dlen = i2d_ECDSA_SIG(es, &der);
    ECDSA_SIG_free(es);
    if (dlen <= 0) return false;
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    if (!md) {
        OPENSSL_free(der);
        throw std::bad_alloc();
    }
    bool ok = EVP_DigestVerifyInit(md, nullptr, EVP_sha256(), nullptr, pub) == 1 &&
              EVP_DigestVerify(md, der, static_cast<size_t>(dlen), msg.data(), msg.size()) == 1;
    EVP_MD_CTX_free(md);
    OPENSSL_free(der);
    return ok;
}

const SigningKey& attestationKey() {
    // Process setup, not work of whichever run first asks for it: its keygen
    // is excluded from the operation counters (runs stay reproducible).
    static const SigningKey& key = [] () -> const SigningKey& {
        const OpCounts saved = g_ops;
        static SigningKey k;
        g_ops = saved;
        return k;
    }();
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
uint32_t getU32(const Bytes& b, size_t off) {
    if (off + 4 > b.size()) throw std::out_of_range("getU32 past end");
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(b[off + i]) << (8 * i);
    return v;
}
uint64_t getU64(const Bytes& b, size_t off) {
    if (off + 8 > b.size()) throw std::out_of_range("getU64 past end");
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(b[off + i]) << (8 * i);
    return v;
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

namespace plosha {
namespace {
double medianOf(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}
// Median CPU ms of one call of fn over reps repetitions (after warm-up).
double timeOp(int reps, const std::function<void()>& fn) {
    for (int i = 0; i < 3; ++i) fn();
    std::vector<double> t;
    t.reserve(reps);
    for (int i = 0; i < reps; ++i) {
        const double t0 = threadCpuMs();
        fn();
        t.push_back(threadCpuMs() - t0);
    }
    return medianOf(t);
}
}  // namespace

CostModel measureCostModel(const PaillierKeyPair& kp) {
    // Batches of B calls per sample so that sub-microsecond operations are
    // above the clock resolution.
    constexpr int B = 64;
    constexpr size_t kSmall = 64, kLarge = 16384;
    CostModel m;
    PaillierOps ops(kp.pub());
    BnPtr acc = ops.identity();
    BnPtr c = ops.encrypt(12345);
    m.call_ms[kOpPaillierEnc] = timeOp(100, [&] { for (int i = 0; i < 4; ++i) ops.encrypt(777); }) / 4;
    m.call_ms[kOpPaillierMul] = timeOp(100, [&] { for (int i = 0; i < B; ++i) ops.mulInto(acc.get(), c.get()); }) / B;
    m.call_ms[kOpPaillierDec] = timeOp(40, [&] { (void)kp.decrypt(c.get()); });
    m.call_ms[kOpKeyGen] = timeOp(40, [&] { SigningKey k; });
    m.call_ms[kOpRandom] = timeOp(100, [&] { for (int i = 0; i < B; ++i) randomBytes(32); }) / B;
    const Bytes key = randomBytes(32);
    const auto nonce = makeNonce(1, 1);
    // Linear fit cost(bytes) = call + byte * bytes from two message sizes.
    auto fit = [&](Op op, const std::function<void(const Bytes&)>& fn, int batch) {
        const Bytes small(kSmall, 0x5a), large(kLarge, 0xa5);
        const double ts = timeOp(100, [&] { for (int i = 0; i < batch; ++i) fn(small); }) / batch;
        const double tl = timeOp(100, [&] { for (int i = 0; i < batch; ++i) fn(large); }) / batch;
        m.byte_ms[op] = std::max(0.0, (tl - ts) / static_cast<double>(kLarge - kSmall));
        m.call_ms[op] = std::max(ts - m.byte_ms[op] * kSmall, 1e-6);
    };
    fit(kOpAeadEnc, [&](const Bytes& b) { aeadEncrypt(key, nonce, {}, b); }, 16);
    {
        const Bytes small(kSmall, 0x5a), large(kLarge, 0xa5);
        const Bytes cs = aeadEncrypt(key, nonce, {}, small), cl = aeadEncrypt(key, nonce, {}, large);
        Bytes pt;
        const double ts = timeOp(100, [&] { for (int i = 0; i < 16; ++i) aeadDecrypt(key, nonce, {}, cs, pt); }) / 16;
        const double tl = timeOp(100, [&] { for (int i = 0; i < 16; ++i) aeadDecrypt(key, nonce, {}, cl, pt); }) / 16;
        const double nb = static_cast<double>(cl.size() - cs.size());
        m.byte_ms[kOpAeadDec] = std::max(0.0, (tl - ts) / nb);
        m.call_ms[kOpAeadDec] = std::max(ts - m.byte_ms[kOpAeadDec] * cs.size(), 1e-6);
    }
    fit(kOpHmac, [&](const Bytes& b) { hmacSha256(key, b); }, 16);
    fit(kOpSha256, [&](const Bytes& b) { sha256(b); }, 16);
    SigningKey sk;
    fit(kOpSign, [&](const Bytes& b) { sk.sign(b); }, 1);
    const Bytes ss = sk.sign(Bytes(kSmall, 0x5a)), sl = sk.sign(Bytes(kLarge, 0xa5));
    {
        const Bytes small(kSmall, 0x5a), large(kLarge, 0xa5);
        const double ts = timeOp(100, [&] { (void)verifySignature(sk.pkey(), small, ss); });
        const double tl = timeOp(100, [&] { (void)verifySignature(sk.pkey(), large, sl); });
        m.byte_ms[kOpVerify] = std::max(0.0, (tl - ts) / static_cast<double>(kLarge - kSmall));
        m.call_ms[kOpVerify] = std::max(ts - m.byte_ms[kOpVerify] * kSmall, 1e-6);
    }
    {
        // Multiply-adds in the shape of a dense-layer forward pass.
        constexpr int kIn = 128, kOut = 64;
        std::vector<double> w(kIn * kOut, 0.01), x(kIn, 1.0), y(kOut, 0.0);
        volatile double sink = 0;
        const double t = timeOp(100, [&] {
            for (int o = 0; o < kOut; ++o) {
                double s = 0;
                for (int i = 0; i < kIn; ++i) s += w[o * kIn + i] * x[i];
                y[o] = s;
            }
            sink = sink + y[0];
        });
        m.call_ms[kOpFlop] = std::max(t / (kIn * kOut), 1e-9);
        m.byte_ms[kOpFlop] = 0.0;
    }
    if (!m.valid()) throw std::runtime_error("cost model calibration produced invalid costs");
    return m;
}

}  // namespace plosha

namespace plosha {
bool PaillierPublic::sumFits(uint64_t reports, uint64_t d_max) const {
    BnPtr a = bnNew(), b = bnNew();
    BN_CTX* ctx = BN_CTX_new();
    if (!ctx || !BN_set_word(a.get(), reports) || !BN_set_word(b.get(), d_max) ||
        !BN_mul(a.get(), a.get(), b.get(), ctx)) {
        BN_CTX_free(ctx);
        throw std::runtime_error("sum bound computation failed");
    }
    BN_CTX_free(ctx);
    return BN_cmp(a.get(), n_.get()) < 0;
}
}  // namespace plosha
