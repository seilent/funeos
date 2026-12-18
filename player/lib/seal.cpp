#include "seal.h"

#include <cerrno>
#include <cstring>
#include <string.h>
#include <unistd.h>

#include "mbedtls/chachapoly.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"

#include "../core/ifaces.h"
#include "../core/rand.h"

namespace fd {

namespace {

constexpr int kRandomTries = 50;
constexpr useconds_t kRandomWaitUs = 20000;

}

bool seal_random(uint8_t* out, size_t n)
{
    size_t got = 0;
    int tries = 0;
    while (got < n) {
        ssize_t r = rand_fill(out + got, n - got);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0 && errno != EAGAIN)
            break;
        if (++tries >= kRandomTries)
            break;
        usleep(kRandomWaitUs);
    }
    if (got == n)
        return true;
    explicit_bzero(out, n);
    return false;
}

size_t seal_size(size_t plain) { return kSealHead + plain + kSealTagBytes; }

bool seal_pbkdf2_sha1(std::string_view pass, std::string_view salt, unsigned rounds, uint8_t* out, size_t n)
{
    bool good = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA1, (const unsigned char*)pass.data(), pass.size(),
                                              (const unsigned char*)salt.data(), salt.size(), rounds, (uint32_t)n,
                                              out) == 0;
    if (!good)
        explicit_bzero(out, n);
    return good;
}

bool SealKey::set(const uint8_t* key, size_t n)
{
    clear();
    if (n != kSealKeyBytes)
        return false;
    memcpy(key_, key, n);
    ready_ = true;
    return true;
}

void SealKey::clear()
{
    explicit_bzero(key_, sizeof key_);
    ready_ = false;
}

bool SealKey::derive(const SealKind& kind, uint8_t* out) const
{
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return ready_ && kind.label && md &&
           mbedtls_hkdf(md, nullptr, 0, key_, sizeof key_, (const unsigned char*)kind.label, strlen(kind.label), out,
                        kSealKeyBytes) == 0;
}

bool SealKey::hkdf(const char* info, const uint8_t* salt, size_t salt_n, uint8_t* out, size_t n) const
{
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return ready_ && info && md &&
           mbedtls_hkdf(md, salt, salt_n, key_, sizeof key_, (const unsigned char*)info, strlen(info), out, n) == 0;
}

bool SealKey::seal(const SealKind& kind, const std::string& context, const std::string& plain, std::string& out) const
{
    uint8_t k[kSealKeyBytes];
    if (!derive(kind, k))
        return false;
    std::string s(seal_size(plain.size()), '\0');
    uint8_t* p = (uint8_t*)&s[0];
    memcpy(p, kSealMagic, 4);
    p[4] = kind.id;
    bool ok = seal_random(p + 5, kSealNonceBytes);
    std::string aad = s.substr(0, kSealHead) + context;
    mbedtls_chachapoly_context c;
    mbedtls_chachapoly_init(&c);
    ok = ok && mbedtls_chachapoly_setkey(&c, k) == 0 &&
         mbedtls_chachapoly_encrypt_and_tag(&c, plain.size(), p + 5, (const unsigned char*)aad.data(), aad.size(),
                                            (const unsigned char*)plain.data(), p + kSealHead,
                                            p + kSealHead + plain.size()) == 0;
    mbedtls_chachapoly_free(&c);
    explicit_bzero(k, sizeof k);
    if (!ok)
        return false;
    out.swap(s);
    return true;
}

bool SealKey::open(const SealKind& kind, const std::string& context, const std::string& sealed,
                   std::string& plain) const
{
    if (sealed.size() < seal_size(0) || memcmp(sealed.data(), kSealMagic, 4) != 0 || (uint8_t)sealed[4] != kind.id)
        return false;
    uint8_t k[kSealKeyBytes];
    if (!derive(kind, k))
        return false;
    const uint8_t* p = (const uint8_t*)sealed.data();
    size_t n = sealed.size() - seal_size(0);
    std::string s(n, '\0');
    std::string aad = sealed.substr(0, kSealHead) + context;
    mbedtls_chachapoly_context c;
    mbedtls_chachapoly_init(&c);
    bool ok = mbedtls_chachapoly_setkey(&c, k) == 0 &&
              mbedtls_chachapoly_auth_decrypt(&c, n, p + 5, (const unsigned char*)aad.data(), aad.size(),
                                              p + kSealHead + n,
                                              p + kSealHead, n ? (uint8_t*)&s[0] : nullptr) == 0;
    mbedtls_chachapoly_free(&c);
    explicit_bzero(k, sizeof k);
    if (!ok) {
        if (n)
            explicit_bzero(&s[0], n);
        return false;
    }
    plain.swap(s);
    if (!s.empty())
        explicit_bzero(&s[0], s.size());
    return true;
}

}
