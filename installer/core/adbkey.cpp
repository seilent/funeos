#include "adbkey.h"

#include <vector>

#include "mbedtls/base64.h"
#include "mbedtls/bignum.h"
#include "mbedtls/pk.h"
#include "mbedtls/rsa.h"

#include "../../player/lib/md5.h"
#include "os.h"

namespace fd::inst {

namespace {

constexpr int kExponent = 65537;

mbedtls_pk_context* ctx(void* p) { return (mbedtls_pk_context*)p; }

void put_le32(std::string& s, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        s += (char)(uint8_t)(v >> (8 * i));
}

bool put_words(std::string& s, const mbedtls_mpi& x)
{
    uint8_t b[kAdbKeyWords * 4];
    if (mbedtls_mpi_write_binary_le(&x, b, sizeof b) != 0)
        return false;
    s.append((const char*)b, sizeof b);
    return true;
}

struct Mpis {
    mbedtls_mpi n, e, r, rr;
    Mpis()
    {
        mbedtls_mpi_init(&n);
        mbedtls_mpi_init(&e);
        mbedtls_mpi_init(&r);
        mbedtls_mpi_init(&rr);
    }
    ~Mpis()
    {
        mbedtls_mpi_free(&rr);
        mbedtls_mpi_free(&r);
        mbedtls_mpi_free(&e);
        mbedtls_mpi_free(&n);
    }
};

}

int adb_rng(void*, unsigned char* out, size_t n) { return random_bytes(out, n) ? 0 : -1; }

AdbKey::AdbKey() : pk_(new mbedtls_pk_context) { mbedtls_pk_init(ctx(pk_)); }

AdbKey::~AdbKey()
{
    mbedtls_pk_free(ctx(pk_));
    delete ctx(pk_);
}

bool AdbKey::load(const std::string& pem)
{
    mbedtls_pk_free(ctx(pk_));
    mbedtls_pk_init(ctx(pk_));
    ready_ = false;
    if (mbedtls_pk_parse_key(ctx(pk_), (const unsigned char*)pem.c_str(), pem.size() + 1, nullptr, 0, adb_rng, nullptr) !=
            0 ||
        mbedtls_pk_get_type(ctx(pk_)) != MBEDTLS_PK_RSA)
        return false;
    mbedtls_rsa_context* r = mbedtls_pk_rsa(*ctx(pk_));
    Mpis m;
    if (mbedtls_rsa_get_len(r) != kAdbSigLen || mbedtls_rsa_export(r, nullptr, nullptr, nullptr, nullptr, &m.e) != 0 ||
        mbedtls_mpi_cmp_int(&m.e, kExponent) != 0)
        return false;
    ready_ = mbedtls_rsa_set_padding(r, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE) == 0;
    return ready_;
}

bool AdbKey::generate()
{
    mbedtls_pk_free(ctx(pk_));
    mbedtls_pk_init(ctx(pk_));
    ready_ = false;
    if (mbedtls_pk_setup(ctx(pk_), mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)) != 0)
        return false;
    mbedtls_rsa_context* r = mbedtls_pk_rsa(*ctx(pk_));
    ready_ = mbedtls_rsa_gen_key(r, adb_rng, nullptr, kAdbKeyBits, kExponent) == 0 &&
             mbedtls_rsa_set_padding(r, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE) == 0;
    return ready_;
}

std::string AdbKey::pem() const
{
    if (!ready_)
        return "";
    std::vector<unsigned char> b(8192);
    if (mbedtls_pk_write_key_pem(ctx(pk_), b.data(), b.size()) != 0)
        return "";
    return std::string((const char*)b.data());
}

bool AdbKey::load_or_make(const std::string& path, std::string& why)
{
    std::string text;
    if (read_file(path, text)) {
        if (load(text))
            return true;
        why = path + " is not an RSA 2048 key";
        return false;
    }
    if (file_exists(path)) {
        why = is_link(path) ? "The installer's adb key " + path +
                                  " is a link. Move it away, then run the installer again."
                            : "cannot read " + path;
        return false;
    }
    if (!generate()) {
        why = "the adb key could not be made";
        return false;
    }
    if (!make_dirs(dir_of(path)) || !write_file(path, pem(), true)) {
        why = "cannot write " + path;
        return false;
    }
    return true;
}

std::string AdbKey::sign(const uint8_t* token, size_t n) const
{
    if (!ready_ || n != kAdbTokenLen)
        return "";
    unsigned char sig[kAdbSigLen];
    if (mbedtls_rsa_pkcs1_sign(mbedtls_pk_rsa(*ctx(pk_)), adb_rng, nullptr, MBEDTLS_MD_SHA1, kAdbTokenLen, token, sig) !=
        0)
        return "";
    return std::string((const char*)sig, sizeof sig);
}

std::string AdbKey::blob() const
{
    if (!ready_)
        return "";
    Mpis m;
    if (mbedtls_rsa_export(mbedtls_pk_rsa(*ctx(pk_)), &m.n, nullptr, nullptr, nullptr, &m.e) != 0)
        return "";
    std::string n;
    if (!put_words(n, m.n))
        return "";
    const uint8_t* low = (const uint8_t*)n.data();
    uint32_t n0 = (uint32_t)low[0] | (uint32_t)low[1] << 8 | (uint32_t)low[2] << 16 | (uint32_t)low[3] << 24;
    uint32_t x = n0;
    for (int i = 0; i < 5; i++)
        x *= 2 - n0 * x;
    if (mbedtls_mpi_lset(&m.r, 1) != 0 || mbedtls_mpi_shift_l(&m.r, kAdbKeyBits * 2) != 0 ||
        mbedtls_mpi_mod_mpi(&m.rr, &m.r, &m.n) != 0)
        return "";
    std::string b;
    put_le32(b, kAdbKeyWords);
    put_le32(b, 0u - x);
    b += n;
    if (!put_words(b, m.rr))
        return "";
    put_le32(b, kExponent);
    return b;
}

std::string AdbKey::public_text(const std::string& name) const
{
    std::string b = blob();
    return b.empty() ? "" : base64(b) + " " + name;
}

std::string AdbKey::fingerprint() const
{
    std::string b = blob();
    if (b.empty())
        return "";
    Md5 m;
    m.update(b.data(), b.size());
    std::string hex = m.hex(), out;
    for (size_t i = 0; i < hex.size(); i += 2) {
        if (i)
            out += ':';
        for (size_t j = i; j < i + 2; j++)
            out += (char)(hex[j] >= 'a' ? hex[j] - 'a' + 'A' : hex[j]);
    }
    return out;
}

std::string base64(const std::string& data)
{
    size_t n = 0;
    mbedtls_base64_encode(nullptr, 0, &n, (const unsigned char*)data.data(), data.size());
    std::vector<unsigned char> b(n + 1);
    if (mbedtls_base64_encode(b.data(), b.size(), &n, (const unsigned char*)data.data(), data.size()) != 0)
        return "";
    return std::string((const char*)b.data(), n);
}

std::string adb_key_name() { return "funeos-install@" + host_name(); }

}
