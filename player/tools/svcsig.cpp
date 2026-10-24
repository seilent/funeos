#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../lib/util.h"
#include "../sig/sig.h"
#include "../svc/bundle.h"
#include "../svc/index.h"

using namespace fd;

namespace {

enum Exit { kOk = 0, kSignature = 2, kKey = 3, kRefused = 4, kFile = 7, kUsage = 64 };

int usage()
{
    fprintf(stderr, "usage: funeos-svcsig body MANIFEST BINARY KEYID\n"
                    "       funeos-svcsig pack BODY SIG MANIFEST BINARY OUT\n"
                    "       funeos-svcsig check BUNDLE\n"
                    "       funeos-svcsig index-body JSON KEYID URL\n"
                    "       funeos-svcsig index-pack BODY SIG OUT\n"
                    "       funeos-svcsig index-check JSON SIG URL [NOW]\n");
    return kUsage;
}

bool slurp(const char* path, std::vector<uint8_t>& out, size_t cap)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && read_file(path, out, cap);
}

bool key_hex(const char* s, uint8_t* id)
{
    if (strlen(s) != 2 * sig::kIdLen)
        return false;
    for (size_t i = 0; i < 2 * sig::kIdLen; i++)
        if (!isdigit((unsigned char)s[i]) && (s[i] < 'a' || s[i] > 'f'))
            return false;
    for (size_t i = 0; i < sig::kIdLen; i++) {
        char b[3] = {s[2 * i], s[2 * i + 1], 0};
        id[i] = (uint8_t)strtoul(b, nullptr, 16);
    }
    return true;
}

bool spit(const char* path, const std::vector<Segment>& segs) { return write_atomic(path, segs, "", 0644); }

int put_stdout(const std::string& s) { return fwrite(s.data(), 1, s.size(), stdout) == s.size() ? kOk : kFile; }

int body(char** a)
{
    std::vector<uint8_t> man, bin;
    uint8_t id[sig::kIdLen];
    if (!key_hex(a[2], id))
        return usage();
    if (!slurp(a[0], man, kSvcHeaderMax) || !slurp(a[1], bin, kSvcBinaryMax) || bin.empty()) {
        fprintf(stderr, "funeos-svcsig: cannot read %s or %s, or one is over its cap\n", a[0], a[1]);
        return kFile;
    }
    SvcManifest m;
    SvcManifestError e = svc_manifest_parse(man.data(), man.size(), m);
    if (e != SvcManifestError::None) {
        fprintf(stderr, "funeos-svcsig: manifest %s\n", svc_manifest_error_name(e));
        return kRefused;
    }
    SvcStatement st;
    memcpy(st.key, id, sig::kIdLen);
    st.id = m.id;
    st.boards = m.boards;
    st.version = m.version;
    st.major = m.major;
    st.manifest_len = (uint32_t)man.size();
    sig::sha256(man.data(), man.size(), st.manifest_sha);
    st.binary_len = (uint32_t)bin.size();
    sig::sha256(bin.data(), bin.size(), st.binary_sha);
    std::string b = svc_statement_write(st);
    SvcStatement back;
    size_t used = 0;
    if (!svc_statement_read((const uint8_t*)b.data(), b.size(), back, used) || used != b.size()) {
        fprintf(stderr, "funeos-svcsig: the statement does not fit its caps\n");
        return kRefused;
    }
    return put_stdout(b);
}

int pack(char** a)
{
    std::vector<uint8_t> b, s, man, bin;
    if (!slurp(a[0], b, kSvcHeaderMax) || !slurp(a[1], s, sig::kSigLen + 1) || s.size() != sig::kSigLen ||
        !slurp(a[2], man, kSvcHeaderMax) || !slurp(a[3], bin, kSvcBinaryMax)) {
        fprintf(stderr, "funeos-svcsig: cannot read the parts\n");
        return kFile;
    }
    return spit(a[4], {{b.data(), b.size()}, {s.data(), s.size()}, {man.data(), man.size()}, {bin.data(), bin.size()}})
               ? kOk
               : kFile;
}

int exit_for(SvcSig c)
{
    switch (c) {
    case SvcSig::Ok:
        return kOk;
    case SvcSig::Key:
        return kKey;
    case SvcSig::Layout:
    case SvcSig::Signature:
        return kSignature;
    case SvcSig::File:
    case SvcSig::Io:
        return kFile;
    default:
        return kRefused;
    }
}

int check(char** a)
{
    int fd = open(a[0], O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        printf("file\n");
        return kFile;
    }
    SvcHeader h;
    SvcSig c = svc_bundle_check(fd, h);
    close(fd);
    if (c != SvcSig::Ok) {
        printf("%s\n", svc_sig_name(c));
        return exit_for(c);
    }
    printf("signed %s %u%s\n", h.st.id.c_str(), h.st.version, h.test ? " test" : "");
    return kOk;
}

int index_body(char** a)
{
    std::vector<uint8_t> j;
    uint8_t id[sig::kIdLen];
    if (!key_hex(a[1], id))
        return usage();
    if (!slurp(a[0], j, kSvcIndexMax)) {
        fprintf(stderr, "funeos-svcsig: cannot read %s or it is over %zu bytes\n", a[0], kSvcIndexMax);
        return kFile;
    }
    SvcIndex idx;
    SvcIndexError e = svc_index_parse(j.data(), j.size(), a[2], idx);
    if (e != SvcIndexError::None) {
        fprintf(stderr, "funeos-svcsig: index %s\n", svc_index_error_name(e));
        return kRefused;
    }
    return put_stdout(svc_index_body(id, j.data(), j.size()));
}

int index_pack(char** a)
{
    std::vector<uint8_t> b, s;
    if (!slurp(a[0], b, 256) || !slurp(a[1], s, sig::kSigLen + 1) || s.size() != sig::kSigLen ||
        b.size() + s.size() != kSvcIndexSigLen) {
        fprintf(stderr, "funeos-svcsig: cannot read the parts\n");
        return kFile;
    }
    return spit(a[2], {{b.data(), b.size()}, {s.data(), s.size()}}) ? kOk : kFile;
}

int index_check(int argc, char** a)
{
    std::vector<uint8_t> j, s;
    if (!slurp(a[0], j, kSvcIndexMax) || !slurp(a[1], s, kSvcIndexSigLen + 1)) {
        printf("file\n");
        return kFile;
    }
    int64_t now = argc > 3 ? strtoll(a[3], nullptr, 10) : (int64_t)time(nullptr);
    SvcIndex idx;
    SvcIndexError e = svc_index_check(s.data(), s.size(), j.data(), j.size(), a[2], now, idx);
    if (e != SvcIndexError::None) {
        printf("%s\n", svc_index_error_name(e));
        return e == SvcIndexError::Key                                       ? kKey
               : e == SvcIndexError::Layout || e == SvcIndexError::Signature ? kSignature
                                                                             : kRefused;
    }
    printf("signed seq %u, %zu entries%s%s\n", idx.seq, idx.entries.size(), idx.stale ? ", stale" : "",
           idx.test ? ", test" : "");
    return kOk;
}

}

int main(int argc, char** argv)
{
    if (argc < 2)
        return usage();
    std::string m = argv[1];
    int n = argc - 2;
    char** a = argv + 2;
    if (m == "body" && n == 3)
        return body(a);
    if (m == "pack" && n == 5)
        return pack(a);
    if (m == "check" && n == 1)
        return check(a);
    if (m == "index-body" && n == 3)
        return index_body(a);
    if (m == "index-pack" && n == 3)
        return index_pack(a);
    if (m == "index-check" && (n == 3 || n == 4))
        return index_check(n, a);
    return usage();
}
