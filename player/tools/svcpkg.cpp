#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../sig/sig.h"
#include "../svc/bundle.h"
#include "../svc/manifest.h"

using namespace fd;

namespace {

int usage()
{
    fprintf(stderr, "usage: funeos-svcpkg body MANIFEST PAYLOAD KEYID OUT [ICON...] | write BODY SIG MANIFEST PAYLOAD "
                    "OUT [ICON...] | print PKG | check PKG\n");
    return 64;
}

bool slurp(const char* path, std::string& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool spit(const char* path, const std::string& b)
{
    std::string tmp = std::string(path) + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f || !(f << b) || !f.flush())
            return false;
    }
    return rename(tmp.c_str(), path) == 0;
}

std::string hex(const uint8_t* p, size_t n)
{
    static const char d[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

bool unhex(const std::string& s, uint8_t* out, size_t n)
{
    if (s.size() != n * 2)
        return false;
    for (size_t i = 0; i < n; i++) {
        char b[3] = {s[2 * i], s[2 * i + 1], 0};
        char* e = nullptr;
        unsigned long v = strtoul(b, &e, 16);
        if (*e)
            return false;
        out[i] = (uint8_t)v;
    }
    return true;
}

bool parts(const char* man_path, const char* pay_path, int nicons, char** icon_paths, SvcManifest& m, std::string& man,
           std::string& icons, std::string& pay)
{
    if (!slurp(man_path, man) || !slurp(pay_path, pay)) {
        fprintf(stderr, "funeos-svcpkg: cannot read the manifest or the payload\n");
        return false;
    }
    SvcManifestError e = svc_manifest_parse((const uint8_t*)man.data(), man.size(), m);
    if (e != SvcManifestError::None) {
        fprintf(stderr, "funeos-svcpkg: the manifest does not parse: %s\n", svc_manifest_error_name(e));
        return false;
    }
    icons.clear();
    for (int i = 0; i < nicons; i++) {
        std::string b;
        if (!slurp(icon_paths[i], b)) {
            fprintf(stderr, "funeos-svcpkg: cannot read %s\n", icon_paths[i]);
            return false;
        }
        icons += b;
    }
    if (!svc_icons_ok(m, (const uint8_t*)icons.data(), icons.size())) {
        fprintf(stderr, "funeos-svcpkg: the icons are not the manifest's icons in its order\n");
        return false;
    }
    return true;
}

int body(int argc, char** argv)
{
    if (argc < 6)
        return usage();
    SvcManifest m;
    std::string man, icons, pay;
    if (!parts(argv[2], argv[3], argc - 6, argv + 6, m, man, icons, pay))
        return 1;
    sig::SvcStatement st;
    if (!unhex(argv[4], st.id, sig::kIdLen)) {
        fprintf(stderr, "funeos-svcpkg: KEYID wants 16 hex digits\n");
        return 64;
    }
    st.app = m.id;
    st.boards = m.boards;
    st.version = m.version;
    st.major = m.major;
    st.kind = m.kind;
    st.manifest_len = (uint32_t)man.size();
    sig::sha256(man.data(), man.size(), st.manifest_sha);
    st.icons_len = (uint32_t)icons.size();
    sig::sha256(icons.data(), icons.size(), st.icons_sha);
    st.payload_len = (uint32_t)pay.size();
    sig::sha256(pay.data(), pay.size(), st.payload_sha);
    if (!spit(argv[5], svc_statement_write(st))) {
        fprintf(stderr, "funeos-svcpkg: cannot write %s\n", argv[5]);
        return 1;
    }
    std::string boards;
    for (uint8_t b : st.boards)
        boards += (boards.empty() ? "" : ",") + std::to_string(b);
    printf("app %s %u boards %s\n", st.app.c_str(), st.version, boards.c_str());
    return 0;
}

int write_pkg(int argc, char** argv)
{
    if (argc < 7)
        return usage();
    std::string st, sigb, man, icons, pay;
    SvcManifest m;
    if (!slurp(argv[2], st) || !slurp(argv[3], sigb) || sigb.size() != sig::kSigLen) {
        fprintf(stderr, "funeos-svcpkg: want a statement body and a 64 byte signature\n");
        return 1;
    }
    if (!parts(argv[4], argv[5], argc - 7, argv + 7, m, man, icons, pay))
        return 1;
    if (!spit(argv[6], st + sigb + man + icons + pay)) {
        fprintf(stderr, "funeos-svcpkg: cannot write %s\n", argv[6]);
        return 1;
    }
    return 0;
}

int print_or_check(const char* path, bool print)
{
    std::string b;
    if (!slurp(path, b)) {
        fprintf(stderr, "funeos-svcpkg: cannot read %s\n", path);
        return 1;
    }
    SvcHeader h;
    SvcSig c = svc_bundle_check((const uint8_t*)b.data(), b.size(), h);
    if (print) {
        sig::SvcStatement st;
        size_t used = 0;
        if (sig::parse_svc((const uint8_t*)b.data(), b.size(), st, used)) {
            printf("app %s %u\n", st.app.c_str(), st.version);
            printf("kind %u major %u boards %zu\n", st.kind, st.major, st.boards.size());
            printf("key %s%s\n", hex(st.id, sig::kIdLen).c_str(), h.test ? " test" : "");
            printf("manifest %u icons %u payload %u\n", st.manifest_len, st.icons_len, st.payload_len);
            printf("payload sha256 %s\n", hex(st.payload_sha, sig::kShaLen).c_str());
        }
        uint8_t sum[sig::kShaLen];
        sig::sha256(b.data(), b.size(), sum);
        printf("file %zu sha256 %s\n", b.size(), hex(sum, sig::kShaLen).c_str());
    }
    printf("%s\n", svc_sig_name(c));
    return c == SvcSig::Ok ? 0 : 1;
}

}

int main(int argc, char** argv)
{
    if (argc < 2)
        return usage();
    std::string cmd = argv[1];
    if (cmd == "body")
        return body(argc, argv);
    if (cmd == "write")
        return write_pkg(argc, argv);
    if ((cmd == "print" || cmd == "check") && argc == 3)
        return print_or_check(argv[2], cmd == "print");
    return usage();
}
