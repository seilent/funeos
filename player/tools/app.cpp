#include <cstdint>
#include <string>

#include "../audio/src/decoder.h"
#include "../audio/src/dsd512fir.h"
#include "../audio/src/dsdrate.h"
#include "../audio/src/eq.h"
#include "../audio/src/format.h"
#include "../audio/src/source.h"
#include "../audio/src/waker.h"
#include "../board/board.h"
#include "../board/glkinds.h"
#include "../board/kinds.h"
#include "../core/ifaces.h"
#include "../core/jpeg.h"
#include "../core/json.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/plat.h"
#include "../core/plat_linux.h"
#include "../core/rand.h"
#include "../lib/crc.h"
#include "../lib/fetchtab.h"
#include "../lib/lrc.h"
#include "../lib/remote.h"
#include "../lib/seal.h"
#include "../lib/util.h"
#include "../link/frame.h"
#include "../link/proto.h"
#include "../net/clock.h"
#include "../net/dns.h"
#include "../net/http.h"
#include "../net/net.h"
#include "../net/randfill.h"
#include "../net/tls.h"
#include "../net/url.h"
#include "../net/wifi.h"
#include "../net/wpactl.h"
#include "../svc/admit.h"
#include "../svc/ipc.h"
#include "../svc/manifest.h"
#include "../svc/page.h"
#include "../svc/proto.h"

namespace {

void use()
{
    fa::EqProfile eq;
    fa::parse_autoeq("", eq, nullptr);
    int w = 0, h = 0;
    bool progressive = false;
    fd::jpeg_info(nullptr, 0, w, h, progressive);
    fd::JsonReader json;
    json.feed("{}", 2);
    fd::log_info("%s", "app");
    fd::lrc_parse(nullptr, 0);
    fd::SealKey key;
    key.set(nullptr, 0);
    fd::crc32("", 0);
    fd::link_err_text(0);
    fd::build_utc();
    uint8_t q[fd::kSntpBytes];
    fd::sntp_request(q, 0);
    fd::dns_name_ok("app");
    int64_t utc = 0;
    fd::http_date("", utc);
    fd::net_now_ms();
    std::string err;
    fd::tls_global(err);
    fd::Url url;
    fd::url_parse("", url);
    fd::svc_text_ok("");
    fd::svc_id_ok("");
}

}

int main(int argc, char**)
{
    void (*volatile run)() = use;
    if (argc > 1)
        run();
    return 0;
}
