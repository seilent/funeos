#include "scrobkey.h"

#include <cstddef>
#include <cstdint>
#include <string.h>

#include "../sig/sig.h"

namespace fd {

extern const unsigned char kScrobLfmKey[32];
extern const unsigned char kScrobLfmSecret[32];
extern const size_t kScrobLfmKeyLen;
extern const size_t kScrobLfmSecretLen;

namespace {

void unmask(const char* field, const unsigned char* in, size_t n, std::string& out)
{
    out.assign(n, '\0');
    std::string seed = std::string("funeos-lastfm embedded ") + field + " ";
    seed.append(4, '\0');
    uint8_t block[32];
    sig::sha256(seed.data(), seed.size(), block);
    for (size_t i = 0; i < n; i++)
        out[i] = (char)(in[i] ^ block[i]);
    explicit_bzero(block, sizeof block);
}

void wipe(std::string& s)
{
    if (!s.empty())
        explicit_bzero(&s[0], s.size());
    s.clear();
}

}

bool scrob_lfm_pair(std::string& key, std::string& secret)
{
    wipe(key);
    wipe(secret);
    if (kScrobLfmKeyLen != 32 || kScrobLfmSecretLen != 32)
        return false;
    unmask("key", kScrobLfmKey, kScrobLfmKeyLen, key);
    unmask("secret", kScrobLfmSecret, kScrobLfmSecretLen, secret);
    return true;
}

}
