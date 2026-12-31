#include "scrobsend.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../core/ifaces.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/cardlog.h"
#include "../lib/persist.h"
#include "../lib/playlog.h"
#include "../lib/seal.h"
#include "../lib/util.h"
#include "../link/proto.h"
#include "../link/server.h"
#include "../net/api.h"
#include "../svc/store.h"
#include "../sys/sys.h"
#include "../ui/app.h"

namespace fd {

namespace {

constexpr const char* kAuthContext = "scrob/auth.bin";
constexpr SealKind kAuthSeal{kScrobAuthSealId, kScrobAuthSealLabel};
constexpr const char* kAuthDevContext = "scrob/authdev.bin";
constexpr SealKind kAuthDevSeal{kScrobAuthDevSealId, kScrobAuthDevSealLabel};
constexpr uint8_t kStateDevVersion = 1;
constexpr int64_t kDayS = 86400;
const int kOrder[kScrobSvcs] = {kScrobLastFm, kScrobListenBrainz};
const char* const kSvcName[kScrobSvcs] = {"lastfm", "listenbrainz"};

template <class T> void put(std::string& out, const T& v) { out.append((const char*)&v, sizeof v); }

template <class T> void put(std::vector<uint8_t>& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
}

void put_str(std::string& out, const std::string& s)
{
    put(out, (uint32_t)s.size());
    out += s;
}

struct Reader {
    const uint8_t* p;
    size_t n, at = 0;
    bool ok = true;
    template <class T> T get()
    {
        T v{};
        ok = ok && n - at >= sizeof v;
        if (ok) {
            memcpy(&v, p + at, sizeof v);
            at += sizeof v;
        }
        return v;
    }
    std::string str()
    {
        uint32_t len = get<uint32_t>();
        ok = ok && len <= 65536 && n - at >= len;
        if (!ok)
            return {};
        std::string s((const char*)p + at, len);
        at += len;
        return s;
    }
};

struct Drop : NetSink {
    void put(const uint8_t*, size_t) override {}
};

std::string file(const std::string& dir, const char* name) { return dir + "/" + name; }

void own_dir(const std::string& dir)
{
    mkdirs(dir_of(dir));
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
        return;
    chmod(dir.c_str(), 0700);
}

bool write_secret(const std::string& path, const void* p, size_t n)
{
    bool ok = write_atomic(path, p, n, "", 0600);
    if (ok)
        chmod(path.c_str(), 0600);
    return ok;
}

void wipe_bytes(std::vector<uint8_t>& v)
{
    if (!v.empty())
        explicit_bzero(v.data(), v.size());
    v.clear();
}

bool contains(const std::vector<uint32_t>& v, uint32_t x) { return std::find(v.begin(), v.end(), x) != v.end(); }

void login_wipe(ScrobLogin& l)
{
    svc_wipe(l.user);
    svc_wipe(l.secret);
    svc_wipe(l.key);
    svc_wipe(l.api_secret);
    l.has = false;
}

bool open_set(const std::string& dir, const char* kn, const char* bn, bool dev, ScrobAuthSet& set)
{
    std::vector<uint8_t> key, sealed;
    bool ok = false;
    if (read_file(file(dir, kn), key, 64) && key.size() == kSealKeyBytes &&
        read_file(file(dir, bn), sealed, 64 * 1024)) {
        SealKey v;
        std::string plain, s(sealed.begin(), sealed.end());
        v.set(key.data(), key.size());
        if (dev ? scrob_authdev_open(v, s, plain) : scrob_auth_open(v, s, plain))
            ok = scrob_auth_parse(plain, set);
        svc_wipe(plain);
    }
    wipe_bytes(key);
    return ok;
}

bool seal_set(const std::string& dir, const char* kn, const char* bn, bool dev, ScrobAuthSet& set)
{
    own_dir(dir);
    std::vector<uint8_t> key;
    std::string kp = file(dir, kn);
    if (!read_file(kp, key, 64) || key.size() != kSealKeyBytes) {
        key.assign(kSealKeyBytes, 0);
        if (!seal_random(key.data(), key.size()) || !write_secret(kp, key.data(), key.size())) {
            wipe_bytes(key);
            scrob_auth_wipe(set);
            return false;
        }
    }
    SealKey v;
    v.set(key.data(), key.size());
    wipe_bytes(key);
    std::string plain = scrob_auth_bytes(set), sealed;
    scrob_auth_wipe(set);
    bool ok = (dev ? scrob_authdev_seal(v, plain, sealed) : scrob_auth_seal(v, plain, sealed)) &&
              write_secret(file(dir, bn), sealed.data(), sealed.size());
    svc_wipe(plain);
    return ok;
}

}

ScrobFacts scrob_facts(const App& app, const LinkServer& link, const NetService* net, const Sys* sys, int64_t now,
                       bool ring)
{
    ScrobFacts f;
    f.wall = app.link_wall();
    f.timed = App::wall_known(f.wall);
    std::string key;
    f.card = app.link_log_key(key) && !key.empty();
    f.bind = app.link_bind_key();
    f.key = std::move(key);
    if (app.prefs().companion)
        f.phone = app.prefs().companion_phone;
    f.defer = link.scrob_defer(now) || (sys && sys->power_pending());
    f.reader = link.card_reader();
    f.card_peer = link.card_linked();
    f.netoff = net && net->netoff();
    f.up = net && net->link_up() && !f.netoff;
    f.radio_busy = app.wifi_busy();
    f.radio_ok = app.radio_possible();
    f.storage = app.storage_shown();
    f.idle = app.scrob_idle(now, kScrobIdleMs);
    if (!f.idle && log_info_on())
        f.idle_terms = app.scrob_idle_terms(now, kScrobIdleMs, true);
    f.idle_long = app.scrob_idle(now, kScrobBringupIdleMs);
    f.mtp = sys && sys->usb_mtp_up();
    const SleepFacts& sf = app.sleep_facts();
    f.sleep = sf.menu_wait || sf.menu_pending || sf.running || app.menu_sleep_pending() ||
              (!app.screen_on() && app.sleep_ready(now, false) == SleepBlock::None);
    f.battery = sys && sys->battery_ok() ? sys->battery_capacity() : -1;
    f.ring = ring;
    f.bt_audio = app.bt_streams();
    return f;
}

std::string scrob_auth_bytes(const ScrobAuthSet& a)
{
    std::string b;
    put(b, kScrobAuthMagic);
    put(b, a.rev);
    put(b, a.enabled);
    put(b, a.confirmed_s);
    put_str(b, a.phone);
    uint8_t n = 0;
    for (const ScrobLogin& l : a.login)
        n += l.has;
    put(b, n);
    for (int s = 0; s < kScrobSvcs; s++) {
        const ScrobLogin& l = a.login[s];
        if (!l.has)
            continue;
        put(b, (uint8_t)s);
        put_str(b, l.user);
        put_str(b, l.secret);
        put_str(b, l.key);
        put_str(b, l.api_secret);
    }
    return b;
}

bool scrob_auth_parse(const std::string& b, ScrobAuthSet& a)
{
    Reader r{(const uint8_t*)b.data(), b.size()};
    ScrobAuthSet x;
    if (r.get<uint32_t>() != kScrobAuthMagic)
        return false;
    x.rev = r.get<uint32_t>();
    x.enabled = r.get<uint8_t>();
    x.confirmed_s = r.get<int64_t>();
    x.phone = r.str();
    uint8_t n = r.get<uint8_t>();
    for (uint8_t i = 0; r.ok && i < n; i++) {
        uint8_t s = r.get<uint8_t>();
        if (s >= kScrobSvcs) {
            r.ok = false;
            break;
        }
        ScrobLogin& l = x.login[s];
        l.has = true;
        l.user = r.str();
        l.secret = r.str();
        l.key = r.str();
        l.api_secret = r.str();
    }
    if (!r.ok || r.at != b.size() || !x.rev) {
        scrob_auth_wipe(x);
        return false;
    }
    scrob_auth_wipe(a);
    a = std::move(x);
    return true;
}

void scrob_auth_wipe(ScrobAuthSet& a)
{
    for (ScrobLogin& l : a.login)
        login_wipe(l);
    a.rev = 0;
    a.enabled = 0;
    a.confirmed_s = 0;
    a.phone.clear();
}

bool scrob_auth_seal(const SealKey& key, const std::string& plain, std::string& sealed)
{
    return key.seal(kAuthSeal, kAuthContext, plain, sealed);
}

bool scrob_auth_open(const SealKey& key, const std::string& sealed, std::string& plain)
{
    return key.open(kAuthSeal, kAuthContext, sealed, plain);
}

bool scrob_authdev_seal(const SealKey& key, const std::string& plain, std::string& sealed)
{
    return key.seal(kAuthDevSeal, kAuthDevContext, plain, sealed);
}

bool scrob_authdev_open(const SealKey& key, const std::string& sealed, std::string& plain)
{
    return key.open(kAuthDevSeal, kAuthDevContext, sealed, plain);
}

std::vector<uint8_t> scrob_devstate_bytes(const ScrobDevState& s)
{
    std::vector<uint8_t> b;
    put(b, kScrobStateDevMagic);
    put(b, kStateDevVersion);
    put(b, s.next_rev);
    for (const ScrobDevSvc& v : s.svc) {
        put(b, v.rev);
        put(b, (uint8_t)v.refused);
        put(b, v.refused_rev);
        put(b, v.parked_rev);
        put(b, v.parked_until);
    }
    return b;
}

bool scrob_devstate_parse(const std::vector<uint8_t>& b, ScrobDevState& s)
{
    Reader r{b.data(), b.size()};
    ScrobDevState x;
    if (r.get<uint32_t>() != kScrobStateDevMagic || r.get<uint8_t>() != kStateDevVersion)
        return false;
    x.next_rev = r.get<uint32_t>();
    for (ScrobDevSvc& v : x.svc) {
        v.rev = r.get<uint32_t>();
        v.refused = r.get<uint8_t>() != 0;
        v.refused_rev = r.get<uint32_t>();
        v.parked_rev = r.get<uint32_t>();
        v.parked_until = r.get<int64_t>();
    }
    if (!r.ok || r.at != b.size() || !x.next_rev)
        return false;
    s = x;
    return true;
}

void scrob_devstate_fit(ScrobDevState& s, const ScrobAuthSet& dev)
{
    uint32_t top = dev.rev;
    for (int k = 0; k < kScrobSvcs; k++) {
        ScrobDevSvc& v = s.svc[k];
        if (!dev.login[k].has)
            v = ScrobDevSvc();
        else if (!v.rev)
            v.rev = dev.rev;
        top = std::max(top, v.rev);
    }
    s.next_rev = std::max(s.next_rev, top + 1);
}

std::vector<uint8_t> scrob_state_bytes(const ScrobState& s)
{
    std::vector<uint8_t> b;
    put(b, kScrobStateMagic);
    put(b, (uint32_t)s.logs.size());
    for (const ScrobMarks& m : s.logs) {
        put(b, m.log);
        for (int k = 0; k < kScrobSvcs; k++) {
            put(b, m.sent[k]);
            put(b, m.unsure_at[k]);
            put(b, (uint32_t)m.unsure[k].size());
            for (uint32_t q : m.unsure[k])
                put(b, q);
        }
        put(b, m.served);
        put(b, m.until_s);
    }
    for (const ScrobSvcState& v : s.svc) {
        put(b, v.retry_at);
        put(b, v.backoff);
        put(b, v.holds);
        put(b, v.read_log);
        put(b, v.read_head);
        put(b, v.read_count);
        put(b, v.read_first);
        put(b, (uint8_t)v.refused);
        put(b, v.refused_rev);
        put(b, v.parked_rev);
        put(b, v.parked_until);
    }
    put(b, s.bringup_s);
    put(b, s.fails);
    return b;
}

bool scrob_state_parse(const std::vector<uint8_t>& b, ScrobState& s)
{
    Reader r{b.data(), b.size()};
    ScrobState x;
    if (r.get<uint32_t>() != kScrobStateMagic)
        return false;
    uint32_t n = r.get<uint32_t>();
    if (n > kScrobLogs)
        return false;
    for (uint32_t i = 0; r.ok && i < n; i++) {
        ScrobMarks m;
        m.log = r.get<uint64_t>();
        for (int k = 0; k < kScrobSvcs; k++) {
            m.sent[k] = r.get<uint32_t>();
            m.unsure_at[k] = r.get<int64_t>();
            uint32_t u = r.get<uint32_t>();
            if (u > kScrobBatch)
                return false;
            for (uint32_t j = 0; r.ok && j < u; j++)
                m.unsure[k].push_back(r.get<uint32_t>());
        }
        m.served = r.get<uint32_t>();
        m.until_s = r.get<int64_t>();
        x.logs.push_back(std::move(m));
    }
    for (ScrobSvcState& v : x.svc) {
        v.retry_at = r.get<int64_t>();
        v.backoff = r.get<int64_t>();
        v.holds = r.get<uint32_t>();
        v.read_log = r.get<uint64_t>();
        v.read_head = r.get<uint32_t>();
        v.read_count = r.get<uint32_t>();
        v.read_first = r.get<int64_t>();
        v.refused = r.get<uint8_t>() != 0;
        v.refused_rev = r.get<uint32_t>();
        v.parked_rev = r.get<uint32_t>();
        v.parked_until = r.get<int64_t>();
    }
    x.bringup_s = r.get<int64_t>();
    x.fails = r.get<uint32_t>();
    if (!r.ok || r.at != b.size())
        return false;
    s = std::move(x);
    return true;
}

void scrob_state_clamp(ScrobState& s, int64_t wall)
{
    for (ScrobMarks& m : s.logs) {
        m.until_s = std::min(m.until_s, wall + kScrobLeaseS);
        for (int k = 0; k < kScrobSvcs; k++)
            m.unsure_at[k] = std::min(m.unsure_at[k], wall);
    }
    for (ScrobSvcState& v : s.svc) {
        v.parked_until = std::min(v.parked_until, wall + kScrobParkS);
        v.retry_at = std::min(v.retry_at, wall + kScrobBackoffMaxS);
        v.read_first = std::min(v.read_first, wall);
    }
    if (s.bringup_s > wall)
        s.bringup_s = wall;
}

ScrobSend::Inbox::~Inbox()
{
    if (fd >= 0)
        ::close(fd);
}

ScrobSend::ScrobSend(const ScrobOptions& o) : o_(o), box_(std::make_shared<Inbox>())
{
    box_->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
}

ScrobSend::~ScrobSend()
{
    if (req_.id && o_.net)
        o_.net->cancel(req_.id);
    if (held_ && o_.hold)
        o_.hold(false);
    scrob_auth_wipe(set_);
    scrob_auth_wipe(pending_);
    scrob_auth_wipe(dev_);
}

void ScrobSend::drain()
{
    uint64_t v;
    if (box_ && box_->fd >= 0) {
        ssize_t r = read(box_->fd, &v, sizeof v);
        (void)r;
    }
}

void ScrobSend::start(int64_t now)
{
    edge_at_ = now;
    std::shared_ptr<Job> j = std::make_shared<Job>();
    load_ = j;
    std::string dir = o_.dir;
    auto job = [j, dir]() {
        own_dir(dir);
        for (const char* n :
             {"auth.key", "auth.bin", "state.bin", "own.bin", "authdev.key", "authdev.bin", "statedev.bin"})
            chmod(file(dir, n).c_str(), 0600);
        std::vector<uint8_t> state, own, stdev;
        ScrobAuthSet set, dev;
        ScrobState st;
        ScrobDevState sd;
        ScrobOwnRec rec[kScrobSvcs];
        bool has_set = open_set(dir, "auth.key", "auth.bin", false, set);
        bool has_dev = open_set(dir, "authdev.key", "authdev.bin", true, dev);
        bool has_state = read_file(file(dir, "state.bin"), state, 256 * 1024) && scrob_state_parse(state, st);
        bool has_stdev = read_file(file(dir, "statedev.bin"), stdev, 4096) && scrob_devstate_parse(stdev, sd);
        bool doubt = !(read_file(file(dir, "own.bin"), own, 512 * 1024) && scrob_own_parse(own, rec));
        std::lock_guard<std::mutex> l(j->mu);
        j->set = std::move(set);
        j->has_set = has_set;
        j->dev = std::move(dev);
        j->has_dev = has_dev;
        j->state = std::move(st);
        j->has_state = has_state;
        j->stdev = sd;
        j->has_stdev = has_stdev;
        for (int s = 0; s < kScrobSvcs; s++)
            j->own[s] = std::move(rec[s]);
        j->own_doubt = doubt;
        j->done = true;
    };
    if (o_.persist) {
        load_seq_ = o_.persist->call(std::move(job));
    } else {
        job();
        load_seq_ = 0;
    }
}

void ScrobSend::load_done(int64_t now, const ScrobFacts& f)
{
    std::shared_ptr<Job> j = load_;
    std::lock_guard<std::mutex> l(j->mu);
    if (!j->done)
        return;
    load_.reset();
    loaded_ = true;
    if (j->has_set) {
        set_ = std::move(j->set);
        disk_confirmed_ = set_.confirmed_s;
    }
    if (j->has_state)
        st_ = std::move(j->state);
    if (j->has_dev)
        dev_ = std::move(j->dev);
    if (j->has_stdev)
        stdev_ = j->stdev;
    scrob_devstate_fit(stdev_, dev_);
    for (int s = 0; s < kScrobSvcs; s++) {
        if (!j->own_doubt)
            own_[s] = std::move(j->own[s]);
        else
            own_[s].from_s = INT64_MAX / 2;
    }
    if (f.timed)
        clamp(f.wall);
    else
        clamp_owed_ = true;
    bool unsure = false;
    const std::deque<PlayEntry>* held = o_.log ? &o_.log->store().entries() : nullptr;
    auto pending = [&](const ScrobOwn& o) {
        auto it = std::lower_bound(held->begin(), held->end(), o.seq,
                                   [](const PlayEntry& e, uint32_t q) { return e.seq < q; });
        return it != held->end() && it->seq == o.seq && (it->card.empty() || o_.log->sub_id(it->card) == o.log);
    };
    for (int s = 0; held && s < kScrobSvcs; s++)
        for (const ScrobOwn& o : own_[s].e) {
            if (o.kind != ScrobOwnKind::Sent || !pending(o))
                continue;
            ScrobMarks& m = marks(o.log);
            if (o.seq <= m.sent[s] || contains(m.unsure[s], o.seq) || m.unsure[s].size() >= kScrobBatch)
                continue;
            m.unsure[s].push_back(o.seq);
            m.unsure_at[s] = f.timed ? f.wall : 0;
            unsure = true;
        }
    if (unsure)
        save_state();
    edge_at_ = now;
    dirty_ = true;
    std::string dl;
    for (int s = 0; s < kScrobSvcs; s++)
        if (dev_.login[s].has)
            dl += std::string(dl.empty() ? "" : " ") + kSvcName[s];
    log_event("funeos: scrobble login %s, device login %s, %zu logs\n", set_.rev ? "held" : "none",
              dl.empty() ? "none" : dl.c_str(), st_.logs.size());
}

void ScrobSend::poll_jobs()
{
    if (!auth_job_ || (o_.persist && auth_seq_ && o_.persist->done_below() <= auth_seq_))
        return;
    std::shared_ptr<Job> j = std::move(auth_job_);
    std::lock_guard<std::mutex> l(j->mu);
    if (j->ok) {
        if (pending_.rev) {
            scrob_auth_wipe(set_);
            set_ = std::move(pending_);
            pending_ = ScrobAuthSet();
            dirty_ = true;
            first_rise_ = true;
        }
        disk_confirmed_ = set_.confirmed_s;
        auth_code_ = 0;
    } else {
        scrob_auth_wipe(pending_);
        auth_code_ = proto::err::busy;
    }
}

bool ScrobSend::refused_now(bool dev, int s) const
{
    if (dev) {
        const ScrobDevSvc& v = stdev_.svc[s];
        return dev_.login[s].has && v.rev && v.refused && v.refused_rev == v.rev;
    }
    return set_.rev && st_.svc[s].refused && st_.svc[s].refused_rev == set_.rev;
}

bool ScrobSend::parked_now(bool dev, int s, int64_t wall) const
{
    if (dev) {
        const ScrobDevSvc& v = stdev_.svc[s];
        return dev_.login[s].has && v.rev && v.parked_rev == v.rev && v.parked_until > wall;
    }
    return set_.rev && st_.svc[s].parked_rev == set_.rev && st_.svc[s].parked_until > wall;
}

uint8_t ScrobSend::refused() const
{
    uint8_t b = 0;
    for (int s = 0; s < kScrobSvcs; s++)
        if (refused_now(false, s))
            b |= (uint8_t)(1u << s);
    return b;
}

uint8_t ScrobSend::parked() const
{
    uint8_t b = 0;
    for (int s = 0; s < kScrobSvcs; s++)
        if (parked_now(false, s, wall_))
            b |= (uint8_t)(1u << s);
    return b;
}

uint8_t ScrobSend::device_refused() const
{
    uint8_t b = 0;
    for (int s = 0; s < kScrobSvcs; s++)
        if (refused_now(true, s))
            b |= (uint8_t)(1u << s);
    return b;
}

uint8_t ScrobSend::device_parked() const
{
    uint8_t b = 0;
    for (int s = 0; s < kScrobSvcs; s++)
        if (parked_now(true, s, wall_))
            b |= (uint8_t)(1u << s);
    return b;
}

void ScrobSend::refuse(int s, bool dev, uint32_t rev)
{
    if (dev) {
        stdev_.svc[s].refused = true;
        stdev_.svc[s].refused_rev = rev;
        write_dev(false);
        return;
    }
    st_.svc[s].refused = true;
    st_.svc[s].refused_rev = rev;
}

void ScrobSend::park(int s, bool dev, uint32_t rev, int64_t until)
{
    if (dev) {
        stdev_.svc[s].parked_rev = rev;
        stdev_.svc[s].parked_until = until;
        write_dev(false);
        return;
    }
    st_.svc[s].parked_rev = rev;
    st_.svc[s].parked_until = until;
}

void ScrobSend::write_dev(bool auth)
{
    std::vector<uint8_t> st = scrob_devstate_bytes(stdev_);
    std::shared_ptr<ScrobAuthSet> set;
    if (auth)
        set = std::shared_ptr<ScrobAuthSet>(new ScrobAuthSet(dev_), [](ScrobAuthSet* p) {
            scrob_auth_wipe(*p);
            delete p;
        });
    std::string dir = o_.dir;
    std::shared_ptr<std::atomic<uint32_t>> failed = dev_failed_;
    auto job = [st = std::move(st), set, dir, failed]() {
        own_dir(dir);
        bool ok = write_secret(file(dir, "statedev.bin"), st.data(), st.size());
        if (set)
            ok = seal_set(dir, "authdev.key", "authdev.bin", true, *set) && ok;
        if (!ok)
            failed->fetch_add(1);
    };
    if (o_.persist)
        o_.persist->call(std::move(job));
    else
        job();
}

bool ScrobSend::device_login(int s, ScrobLogin l)
{
    if (!loaded_ || s < 0 || s >= kScrobSvcs || !l.has || l.secret.empty() ||
        (s == kScrobLastFm && (l.key.empty() || l.api_secret.empty()))) {
        login_wipe(l);
        return false;
    }
    uint32_t r = stdev_.next_rev++;
    login_wipe(dev_.login[s]);
    dev_.login[s] = std::move(l);
    dev_.enabled |= (uint8_t)(1u << s);
    dev_.rev = r;
    stdev_.svc[s] = ScrobDevSvc();
    stdev_.svc[s].rev = r;
    write_dev(true);
    dirty_ = true;
    first_rise_ = true;
    log_event("funeos: scrobble device login %s, rev %u\n", kSvcName[s], r);
    return true;
}

bool ScrobSend::device_logout(int s)
{
    if (!loaded_ || s < 0 || s >= kScrobSvcs || !dev_.login[s].has)
        return false;
    login_wipe(dev_.login[s]);
    dev_.enabled &= (uint8_t)~(1u << s);
    dev_.rev = stdev_.next_rev++;
    stdev_.svc[s] = ScrobDevSvc();
    write_dev(true);
    dirty_ = true;
    log_event("funeos: scrobble device login %s signed out\n", kSvcName[s]);
    return true;
}

int64_t ScrobSend::utc(int64_t wall) const
{
    if (o_.hosted || !o_.log || !o_.log->store().has_zone())
        return wall;
    return wall - o_.log->store().zone_s();
}

void ScrobSend::clamp(int64_t wall)
{
    scrob_state_clamp(st_, wall);
    for (ScrobDevSvc& v : stdev_.svc)
        v.parked_until = std::min(v.parked_until, wall + kScrobParkS);
    int64_t now_s = utc(wall);
    for (ScrobOwnRec& r : own_)
        if (r.from_s != INT64_MAX / 2)
            r.from_s = std::min(r.from_s, now_s);
}

bool ScrobSend::usable(int64_t wall) const
{
    bool dev = device_in_use();
    const ScrobAuthSet& a = use();
    if (!a.rev || !a.enabled)
        return false;
    for (int s = 0; s < kScrobSvcs; s++)
        if ((a.enabled >> s & 1) && (!a.login[s].has || refused_now(dev, s) || parked_now(dev, s, wall)))
            return false;
    return true;
}

const ScrobMarks* ScrobSend::find_marks(uint64_t log) const
{
    for (const ScrobMarks& m : st_.logs)
        if (m.log == log)
            return &m;
    return nullptr;
}

ScrobMarks& ScrobSend::marks(uint64_t log)
{
    for (ScrobMarks& m : st_.logs)
        if (m.log == log)
            return m;
    if (st_.logs.size() >= kScrobLogs)
        st_.logs.erase(st_.logs.begin());
    ScrobMarks m;
    m.log = log;
    st_.logs.push_back(std::move(m));
    return st_.logs.back();
}

uint8_t ScrobSend::sent_to(uint64_t log, uint32_t seq) const
{
    const ScrobMarks* m = find_marks(log);
    uint8_t b = 0;
    for (int s = 0; m && s < kScrobSvcs; s++)
        if (m->sent[s] >= seq)
            b |= (uint8_t)(1u << s);
    return b;
}

bool ScrobSend::uncertain(uint64_t log, uint32_t seq) const
{
    const ScrobMarks* m = find_marks(log);
    for (int s = 0; m && s < kScrobSvcs; s++)
        if (contains(m->unsure[s], seq))
            return true;
    return false;
}

void ScrobSend::save_state()
{
    std::string adopted = key_, k;
    if (o_.log)
        st_.logs.erase(std::remove_if(st_.logs.begin(), st_.logs.end(),
                                      [&](const ScrobMarks& m) {
                                          return !(win_.open && m.log == win_.log) && !o_.log->sub_key(m.log, adopted, k);
                                      }),
                       st_.logs.end());
    std::vector<uint8_t> b = scrob_state_bytes(st_);
    std::string dir = o_.dir;
    auto job = [b = std::move(b), dir]() {
        own_dir(dir);
        write_secret(file(dir, "state.bin"), b.data(), b.size());
    };
    if (o_.persist)
        state_seq_ = o_.persist->call(std::move(job));
    else
        job();
}

void ScrobSend::save_own(bool wait)
{
    for (const ScrobOwn& o : phone_own_)
        for (int s = 0; s < kScrobSvcs; s++)
            scrob_own_add(own_[s], o, utc(wall_));
    phone_own_.clear();
    own_dirty_ = false;
    for (ScrobOwnRec& r : own_)
        scrob_own_floor(r, utc(wall_));
    std::vector<uint8_t> b = scrob_own_bytes(own_);
    std::string dir = o_.dir;
    std::shared_ptr<std::atomic<uint32_t>> failed = own_failed_;
    auto job = [b = std::move(b), dir, failed]() {
        own_dir(dir);
        if (!write_secret(file(dir, "own.bin"), b.data(), b.size()))
            failed->fetch_add(1);
    };
    uint64_t seq = 0;
    if (o_.persist)
        seq = o_.persist->call(std::move(job));
    else
        job();
    if (wait)
        own_seq_ = seq;
}

bool ScrobSend::own_landed() const { return !own_seq_ || !o_.persist || o_.persist->done_below() > own_seq_; }

void ScrobSend::own_doubt()
{
    uint32_t n = own_failed_->load();
    if (n == own_failed_seen_)
        return;
    own_failed_seen_ = n;
    for (ScrobOwnRec& r : own_)
        r.from_s = std::max(r.from_s, utc(wall_));
    fprintf(stderr, "funeos: scrobble own record write failed, shift off before now\n");
}

void ScrobSend::wipe(const char* why)
{
    fprintf(stderr, "funeos: scrobble login wiped, %s\n", why);
    scrob_auth_wipe(set_);
    disk_confirmed_ = 0;
    for (ScrobSvcState& v : st_.svc) {
        v.refused = false;
        v.refused_rev = v.parked_rev = 0;
        v.parked_until = 0;
        v.holds = 0;
    }
    if (o_.log)
        o_.log->done_wipe();
    std::string dir = o_.dir;
    auto job = [dir]() {
        unlink(file(dir, "auth.key").c_str());
        unlink(file(dir, "auth.bin").c_str());
    };
    if (o_.persist)
        o_.persist->call(std::move(job));
    else
        job();
    save_state();
    dirty_ = true;
}

int ScrobSend::auth(const std::string& device, uint32_t rev, bool confirm, uint8_t enabled,
                    std::vector<LinkScrobLogin>& logins)
{
    (void)device;
    if (!loaded_ || auth_job_)
        return proto::err::busy;
    if (confirm) {
        if (!set_.rev || set_.rev != rev)
            return proto::err::staleRev;
        if (!timed_) {
            stamp_owed_ = true;
            return 0;
        }
        set_.confirmed_s = wall_;
        if (wall_ - disk_confirmed_ < kScrobConfirmWriteS)
            return 0;
    } else {
        if (!rev)
            return proto::err::badValue;
        if (!enabled) {
            if (!logins.empty())
                return proto::err::badValue;
            if (set_.rev)
                wipe("cleared by the phone app");
            return 0;
        }
        if (enabled & ~3u)
            return proto::err::badValue;
        ScrobAuthSet n;
        n.rev = rev;
        n.enabled = enabled;
        n.confirmed_s = timed_ ? wall_ : 0;
        n.phone = phone_;
        for (LinkScrobLogin& l : logins) {
            int s = l.service == proto::val::SCROB_SERVICE::lastfm         ? kScrobLastFm
                    : l.service == proto::val::SCROB_SERVICE::listenbrainz ? kScrobListenBrainz
                                                                           : -1;
            if (s < 0 || n.login[s].has || !(enabled >> s & 1) || l.secret.empty() ||
                (s == kScrobLastFm && (l.key.empty() || l.api_secret.empty()))) {
                scrob_auth_wipe(n);
                return proto::err::badValue;
            }
            ScrobLogin& d = n.login[s];
            d.has = true;
            d.user = std::move(l.user);
            d.secret = std::move(l.secret);
            d.key = std::move(l.key);
            d.api_secret = std::move(l.api_secret);
        }
        scrob_auth_wipe(pending_);
        pending_ = std::move(n);
    }
    write_set(confirm ? set_ : pending_);
    return kLinkWait;
}

void ScrobSend::write_set(const ScrobAuthSet& set)
{
    std::shared_ptr<Job> j = std::make_shared<Job>();
    j->set = set;
    std::string dir = o_.dir;
    auto job = [j, dir]() {
        std::lock_guard<std::mutex> l(j->mu);
        j->ok = seal_set(dir, "auth.key", "auth.bin", false, j->set);
        j->done = true;
    };
    auth_job_ = j;
    if (o_.persist) {
        auth_seq_ = o_.persist->call(std::move(job));
    } else {
        job();
        auth_seq_ = 0;
    }
}

int ScrobSend::auth_result()
{
    poll_jobs();
    if (auth_job_)
        return kLinkWait;
    int c = auth_code_;
    auth_code_ = -2;
    return c;
}

void ScrobSend::served(uint64_t log, uint32_t up_to)
{
    if (!up_to)
        return;
    ScrobMarks& m = marks(log);
    m.served = std::max(m.served, up_to);
    m.until_s = timed_ ? wall_ + kScrobLeaseS : 0;
    save_state();
}

void ScrobSend::phone_ack(const std::string& key, uint32_t up_to)
{
    if (!o_.log)
        return;
    uint64_t log = o_.log->sub_id(key);
    const PlayLog& store = o_.log->store();
    for (const PlayEntry& e : store.entries()) {
        if (e.seq > up_to)
            break;
        if (e.card != key)
            continue;
        ScrobListen l;
        if (scrob_map(e, store.has_zone(), store.zone_s(), utc(wall_), l) != ScrobMap::Send)
            continue;
        phone_own_.push_back({log, e.seq, l.start_s, scrob_fold(l.artist), scrob_fold(l.title), ScrobOwnKind::Phone});
    }
    if (phone_own_.size() > 2 * kScrobOwn)
        phone_own_.erase(phone_own_.begin(), phone_own_.begin() + (long)(phone_own_.size() - 2 * kScrobOwn));
    ScrobMarks* m = nullptr;
    for (ScrobMarks& x : st_.logs)
        if (x.log == log)
            m = &x;
    if (m && m->served && up_to >= m->served) {
        m->served = 0;
        m->until_s = 0;
        save_state();
    }
    dirty_ = true;
}

void ScrobSend::walk(int64_t now, const ScrobFacts& f)
{
    dirty_ = false;
    walk_at_ = now + kScrobWaitMs;
    win_cand_.clear();
    sendable_ = 0;
    if (!o_.log || !f.card || f.key.empty() || !f.timed)
        return;
    o_.log->bind(f.bind);
    dirty_ = !o_.log->bound();
    const PlayLog& store = o_.log->store();
    uint64_t log = o_.log->sub_id(f.key);
    const ScrobMarks* m = find_marks(log);
    int64_t lift = INT64_MAX;
    auto at_wall = [&](int64_t s) { return now + std::max<int64_t>(0, s - f.wall) * 1000; };
    o_.log->serve(f.key, 0, [&](const PlayEntry& e) {
        if (win_cand_.size() >= kScrobBatch)
            return false;
        if (m && m->served && e.seq <= m->served && (!m->until_s || f.wall < m->until_s)) {
            if (m->until_s)
                lift = std::min(lift, at_wall(m->until_s));
            return false;
        }
        if (f.mtp && e.placed)
            return false;
        bool exposed = o_.log->exposed(e);
        if (exposed && now - edge_at_ < kScrobExposedWaitS * 1000) {
            lift = std::min(lift, edge_at_ + kScrobExposedWaitS * 1000);
            return false;
        }
        for (int s = 0; m && s < kScrobSvcs; s++)
            if (contains(m->unsure[s], e.seq) && f.wall - m->unsure_at[s] < kScrobExposedWaitS) {
                lift = std::min(lift, at_wall(m->unsure_at[s] + kScrobExposedWaitS));
                return false;
            }
        Entry x;
        x.seq = e.seq;
        x.exposed = exposed || (m && m->served && e.seq <= m->served);
        x.placed = e.placed;
        x.map = scrob_map(e, store.has_zone(), store.zone_s(), utc(f.wall), x.l);
        if (x.map == ScrobMap::Stop)
            return false;
        sendable_ += x.map == ScrobMap::Send;
        win_cand_.push_back(std::move(x));
        return true;
    });
    if (lift != INT64_MAX)
        walk_at_ = std::min(walk_at_, lift);
    uint32_t head = win_cand_.empty() ? 0 : win_cand_.front().seq;
    if (head != head_seq_) {
        head_seq_ = head;
        head_at_ = head ? now : -1;
    }
}

bool ScrobSend::need_send(const Entry& e, int s, int64_t wall) const
{
    if (e.map != ScrobMap::Send)
        return false;
    if (s == kScrobLastFm && utc(wall) - e.l.start_s > kScrobLastFmMaxAgeS)
        return false;
    if (s == kScrobListenBrainz && e.l.start_s < kScrobListenMinS)
        return false;
    return true;
}

bool ScrobSend::open_window(int64_t now, const ScrobFacts& f)
{
    walk(now, f);
    if (win_cand_.empty())
        return false;
    win_ = Win();
    win_.open = true;
    win_.gen = ++win_gen_;
    win_.dev = device_in_use();
    win_.rev = set_rev();
    win_.key = f.key;
    win_.log = o_.log->sub_id(f.key);
    win_.stamps = o_.log->store().stamp_gen();
    win_.e = std::move(win_cand_);
    for (const Entry& e : win_.e)
        win_.placed = win_.placed || e.placed;
    win_cand_.clear();
    std::vector<uint32_t> seqs;
    for (const Entry& e : win_.e)
        seqs.push_back(e.seq);
    o_.log->window(f.key, seqs);
    marks(win_.log);
    first_rise_ = false;
    log_event("funeos: scrobble window %zu plays, %u to %u\n", win_.e.size(), seqs.front(), seqs.back());
    return true;
}

void ScrobSend::close_window(int64_t now, bool acked)
{
    if (!win_.open)
        return;
    if (o_.log) {
        o_.log->window(win_.key, {});
        if (bring_.on && o_.log->store().stamp_gen() != win_.stamps)
            stamp_wait_ = o_.log->store().stamp_gen();
    }
    log_event("funeos: scrobble window closed%s\n", acked ? ", acked" : "");
    win_ = Win();
    dirty_ = true;
    if (bring_.on && !stamp_wait_)
        bringup_end(now, true);
}

void ScrobSend::ack_window(int64_t now, const ScrobFacts& f)
{
    std::vector<ScrobDoneItem> items;
    for (const Entry& e : win_.e) {
        if (e.map != ScrobMap::Send)
            continue;
        uint8_t bits = 0, matched = 0;
        auto it = win_.sent_bits.find(e.seq);
        if (it != win_.sent_bits.end())
            bits = it->second;
        auto mt = win_.matched_bits.find(e.seq);
        if (mt != win_.matched_bits.end())
            matched = mt->second;
        for (int s = 0; s < kScrobSvcs; s++)
            for (const ScrobOwn& o : own_[s].e)
                if (o.kind == ScrobOwnKind::Sent && o.log == win_.log && o.seq == e.seq && !(matched >> s & 1))
                    bits |= (uint8_t)(1u << s);
        if (!bits && !matched)
            continue;
        ScrobDoneItem d;
        d.seq = e.seq;
        d.start_s = e.l.start_s;
        d.artist = e.l.artist;
        d.title = e.l.title;
        d.sent_to = bits;
        items.push_back(std::move(d));
    }
    uint32_t last = win_.e.back().seq;
    o_.log->done_add(win_.key, items);
    o_.log->reader(f.wall, f.timed);
    o_.log->ack(win_.key, last);
    ScrobMarks& m = marks(win_.log);
    for (int s = 0; s < kScrobSvcs; s++)
        m.unsure[s].erase(std::remove_if(m.unsure[s].begin(), m.unsure[s].end(), [&](uint32_t q) { return q <= last; }),
                          m.unsure[s].end());
    log_event("funeos: scrobble window acked up to %u, %zu done items\n", last, items.size());
    close_window(now, true);
    save_state();
}

HttpRequest ScrobSend::base(int64_t now, bool post) const
{
    HttpRequest r;
    r.cls = NetClass::Api;
    r.prio = kPrioReport;
    r.same_host = true;
    r.connect_ms = 10000;
    r.first_byte_ms = 15000;
    int64_t total = kScrobRequestMs;
    if (bring_.on)
        total = std::min(total, bring_.at + kScrobBringupMs - now);
    r.total_ms = (int)std::max<int64_t>(1, total);
    r.redirects = 0;
    r.anchor = true;
    r.max_idle_ms = post ? kScrobPostIdleMs : 0;
    r.body_cap = kScrobPageCap;
    r.headers.emplace_back("User-Agent", scrob_agent(o_.version));
    return r;
}

uint64_t ScrobSend::submit(int64_t now, HttpRequest r, std::shared_ptr<NetSink> sink, Kind kind, int svc)
{
    std::shared_ptr<ScrobJson> js;
    if (kind == Kind::Post)
        js = std::static_pointer_cast<ScrobPostSink>(sink);
    else if (kind == Kind::Read)
        js = std::static_pointer_cast<ScrobReadSink>(sink);
    int64_t total = r.total_ms;
    std::shared_ptr<Inbox> box = box_;
    std::shared_ptr<NetSink> keep = sink;
    uint64_t id = o_.net->submit(std::move(r), sink, [box, keep, js](const NetDone& d) {
        if (js)
            js->end();
        {
            std::lock_guard<std::mutex> l(box->mu);
            box->done.emplace_back(d, keep);
        }
        uint64_t one = 1;
        if (box->fd >= 0) {
            ssize_t w = ::write(box->fd, &one, sizeof one);
            (void)w;
        }
    });
    req_ = Req();
    req_.id = id;
    req_.kind = kind;
    req_.svc = svc;
    req_.deadline = now + total + kScrobDeadlineMs;
    req_.gen = win_.gen;
    req_.log = win_.log;
    req_.dev = device_in_use();
    req_.rev = use_rev(svc);
    req_.sink = std::move(sink);
    next_at_[svc] = now + kScrobSpacingMs[svc];
    return id;
}

void ScrobSend::backoff(int s, int64_t wall, int64_t wait_s)
{
    ScrobSvcState& v = st_.svc[s];
    v.backoff = v.backoff ? std::min(v.backoff * 2, kScrobBackoffMaxS) : kScrobBackoffS;
    v.retry_at = wall + std::max(v.backoff, wait_s);
    first_rise_ = true;
}

void ScrobSend::mark_unsure(int64_t wall)
{
    if (req_.kind != Kind::Post || req_.seqs.empty())
        return;
    ScrobMarks& m = marks(req_.log);
    std::vector<uint32_t>& u = m.unsure[req_.svc];
    for (uint32_t q : req_.seqs)
        if (!contains(u, q) && q > m.sent[req_.svc])
            u.push_back(q);
    while (u.size() > kScrobBatch)
        u.erase(u.begin());
    m.unsure_at[req_.svc] = wall;
    save_state();
}

bool ScrobSend::may_request(int64_t now, const ScrobFacts& f) const
{
    if (req_.id || quiet_ || f.defer || !o_.net || !o_.net->up() || o_.net->down() || !f.up || f.netoff)
        return false;
    if (win_.bringup) {
        if (!bring_.on || !bring_.linked || now - bring_.at >= kScrobBringupMs || !f.idle_long)
            return false;
        if (!f.ring && (bring_.ring_from < 0 || now - bring_.ring_from < kScrobRingWaitMs))
            return false;
    } else if (!f.idle) {
        return false;
    }
    return true;
}

bool ScrobSend::path1_due(int64_t now, const ScrobFacts& f) const
{
    if (!f.up || up_since_ < 0 || now - up_since_ < kScrobSettleMs || now < again_at_ || !f.idle || f.defer ||
        quiet_)
        return false;
    if (!o_.net || !o_.net->up() || o_.net->down() || f.netoff)
        return false;
    for (int s = 0; s < kScrobSvcs; s++)
        if ((use().enabled >> s & 1) && st_.svc[s].retry_at > f.wall)
            return false;
    return first_rise_ || sendable_ >= kScrobWaitEntries || (head_at_ >= 0 && now - head_at_ >= kScrobWaitMs);
}

int64_t ScrobSend::gap() const
{
    return hour_s_ > 0 ? hour_s_ : st_.fails >= kScrobBringupFails ? kScrobBringupSlowS : kScrobBringupS;
}

bool ScrobSend::radio_take_ok(int64_t wall) const
{
    return loaded_ && (!st_.fails || wall < st_.bringup_s || wall - st_.bringup_s >= gap());
}

void ScrobSend::radio_took(int64_t wall)
{
    if (!loaded_)
        return;
    st_.bringup_s = wall;
    save_state();
}

void ScrobSend::radio_missed()
{
    if (!loaded_)
        return;
    st_.fails++;
    save_state();
}

bool ScrobSend::bringup_due(int64_t now, const ScrobFacts& f) const
{
    (void)now;
    if (bring_.on || req_.id || (quiet_ && !form_ && !f.fetch) || f.up || f.radio_busy || f.defer || f.card_peer ||
        !f.idle_long || f.sleep)
        return false;
    if (f.bt_audio)
        return false;
    if (f.battery < kScrobBattery || !f.radio_ok || f.netoff || f.storage || !f.timed)
        return false;
    if (!o_.net || !o_.net->up() || o_.net->down())
        return false;
    if (!probe_ && !form_ && !f.fetch) {
        if (!usable(f.wall) || !sendable_)
            return false;
        for (int s = 0; s < kScrobSvcs; s++)
            if ((use().enabled >> s & 1) && st_.svc[s].retry_at > f.wall + kScrobBringupMs / 1000)
                return false;
    }
    return f.wall - st_.bringup_s >= gap();
}

void ScrobSend::bringup_start(int64_t now, const ScrobFacts& f)
{
    st_.bringup_s = f.wall;
    save_state();
    if (o_.raise)
        o_.raise(kScrobRingMs);
    if (o_.hold)
        o_.hold(true);
    held_ = true;
    bring_ = Bring();
    bring_.on = true;
    bring_.at = now;
    probe_sent_ = false;
    log_event("funeos: scrobble bring-up%s\n", probe_ ? ", probe" : "");
    if (o_.woke)
        o_.woke(now);
}

void ScrobSend::bringup_end(int64_t now, bool linked)
{
    if (!bring_.on)
        return;
    if (o_.hold)
        o_.hold(false);
    if (o_.raise)
        o_.raise(0);
    held_ = false;
    log_event("funeos: scrobble bring-up ends after %lld ms%s\n", (long long)(now - bring_.at),
              linked ? "" : ", no link");
    if (!linked && !probe_) {
        st_.fails++;
        save_state();
    }
    bring_ = Bring();
}

void ScrobSend::read_ask(int64_t now, const ScrobFacts& f)
{
    int s = kOrder[win_.svc];
    ScrobAsk ask;
    if (!win_.check.next(ask)) {
        after_check(now, f, ScrobRead::Ok);
        return;
    }
    if (!may_request(now, f) || now < next_at_[s] || st_.svc[s].retry_at > f.wall)
        return;
    const ScrobLogin& l = use().login[s];
    HttpRequest r = base(now, false);
    if (s == kScrobLastFm) {
        r.url = scrob_lastfm_read(o_.lastfm, l.user, l.key, ask.a, ask.at);
    } else {
        r.url = scrob_lb_read(o_.lb, l.user, ask.at, ask.count);
        r.headers.emplace_back("Authorization", "Token " + trim(l.secret));
    }
    submit(now, std::move(r), std::make_shared<ScrobReadSink>(s == kScrobLastFm), Kind::Read, s);
}

void ScrobSend::begin_check(int64_t now, const ScrobFacts& f)
{
    int s = kOrder[win_.svc];
    ScrobMarks& m = marks(win_.log);
    const PlayLog& store = o_.log->store();
    ScrobCheckIn in;
    in.svc = s;
    in.log = win_.log;
    in.has_c = store.has_zone();
    in.c = store.zone_s();
    in.now_s = utc(f.wall);
    for (const ScrobMarks& x : st_.logs)
        in.sent[x.log] = x.sent[s];
    in.own[0] = &own_[0];
    in.own[1] = &own_[1];
    win_.check_idx.clear();
    for (size_t i = 0; i < win_.e.size(); i++) {
        const Entry& e = win_.e[i];
        if (e.seq <= m.sent[s] || !need_send(e, s, f.wall))
            continue;
        if (!e.exposed && !contains(m.unsure[s], e.seq))
            continue;
        in.e.push_back(e.l);
        win_.check_idx.push_back(i);
    }
    win_.verdict.assign(win_.e.size(), ScrobVerdict::Send);
    win_.checked = true;
    if (!in.e.empty() && !check_off_[s] && use().login[s].user.empty()) {
        check_off_[s] = true;
        fprintf(stderr, "funeos: scrobble %s check off this boot: no user\n", kSvcName[s]);
    }
    if (in.e.empty() || check_off_[s]) {
        if (!in.e.empty())
            log_event("funeos: scrobble %s %zu plays unchecked\n", kSvcName[s], in.e.size());
        after_check(now, f, ScrobRead::Ok, true);
        return;
    }
    win_.check.start(in);
    win_.checking = true;
    read_ask(now, f);
}

void ScrobSend::after_check(int64_t now, const ScrobFacts& f, ScrobRead how, bool skip)
{
    int s = kOrder[win_.svc];
    ScrobMarks& m = marks(win_.log);
    win_.checking = false;
    if (!skip && how != ScrobRead::Permanent) {
        std::vector<ScrobTuple> matched;
        std::vector<ScrobVerdict> v = win_.check.verdicts(matched);
        bool bound = false;
        if (how == ScrobRead::Counted) {
            ScrobSvcState& st = st_.svc[s];
            uint32_t head = 0;
            for (const Entry& e : win_.e)
                if (e.seq > m.sent[s]) {
                    head = e.seq;
                    break;
                }
            if (st.read_log == win_.log && st.read_head == head) {
                st.read_count++;
            } else {
                st.read_log = win_.log;
                st.read_head = head;
                st.read_count = 1;
                st.read_first = f.wall;
            }
            bound = st.read_count >= (uint32_t)kScrobReadRetries && f.wall - st.read_first >= kScrobReadRetryS;
            if (bound) {
                fprintf(stderr, "funeos: scrobble %s check unchecked after read retries\n", kSvcName[s]);
                st.read_count = 0;
                st.read_log = 0;
            }
            save_state();
        }
        size_t n_matched = 0, n_unchecked = 0;
        for (size_t k = 0; k < v.size() && k < win_.check_idx.size(); k++) {
            size_t i = win_.check_idx[k];
            ScrobVerdict x = v[k];
            if (x == ScrobVerdict::Failed)
                x = bound || how == ScrobRead::Ok ? ScrobVerdict::Send : ScrobVerdict::Uncovered;
            if (x == ScrobVerdict::Uncovered && how == ScrobRead::Ok) {
                int& c = uncovered_[s][{win_.log, win_.e[i].seq}];
                if (++c >= kScrobUncoveredWindows) {
                    x = ScrobVerdict::Send;
                    n_unchecked++;
                    uncovered_[s].erase({win_.log, win_.e[i].seq});
                }
            }
            if (x == ScrobVerdict::Matched) {
                n_matched++;
                win_.matched_bits[win_.e[i].seq] |= (uint8_t)(1u << s);
            }
            win_.verdict[i] = x;
        }
        if (n_unchecked)
            fprintf(stderr, "funeos: scrobble %s check %zu unchecked after 3 windows\n", kSvcName[s], n_unchecked);
        if (n_matched)
            log_event("funeos: scrobble %s check %zu of %zu on the account\n", kSvcName[s], n_matched,
                      win_.check_idx.size());
        size_t mi = 0;
        for (size_t k = 0; k < v.size() && k < win_.check_idx.size(); k++)
            if (v[k] == ScrobVerdict::Matched && mi < matched.size()) {
                const ScrobTuple& t = matched[mi++];
                scrob_own_add(own_[s], {win_.log, win_.e[win_.check_idx[k]].seq, t.s, t.a, t.t, ScrobOwnKind::Matched},
                              utc(f.wall));
            }
        if (!matched.empty())
            save_own(false);
    }
    size_t from = win_.e.size();
    for (size_t i = 0; i < win_.e.size(); i++)
        if (win_.e[i].seq > m.sent[s]) {
            from = i;
            break;
        }
    size_t cut = win_.e.size();
    for (size_t i = from; i < win_.e.size(); i++)
        if (win_.verdict[i] == ScrobVerdict::Uncovered || win_.verdict[i] == ScrobVerdict::Failed) {
            cut = i;
            break;
        }
    win_.cut = cut;
    win_.segs.clear();
    if (from < cut)
        win_.segs.push_back({from, cut});
    win_.sending = true;
    win_.own_ready = false;
    next_segment(now, f);
}

void ScrobSend::next_segment(int64_t now, const ScrobFacts& f)
{
    if (o_.log->store().stamp_gen() != win_.stamps) {
        close_window(now, false);
        return;
    }
    if (f.clock_owed)
        return;
    int s = kOrder[win_.svc];
    ScrobMarks& m = marks(win_.log);
    while (!win_.segs.empty()) {
        size_t a = win_.segs.front().first, b = win_.segs.front().second;
        std::vector<size_t> batch;
        for (size_t i = a; i < b; i++)
            if (need_send(win_.e[i], s, f.wall) && win_.verdict[i] != ScrobVerdict::Matched)
                batch.push_back(i);
        if (batch.empty()) {
            m.sent[s] = std::max(m.sent[s], win_.e[b - 1].seq);
            win_.segs.pop_front();
            win_.own_ready = false;
            save_state();
            continue;
        }
        if (f.clock_off && !clock_read_) {
            if (!may_request(now, f) || now < next_at_[s] || st_.svc[s].retry_at > f.wall)
                return;
            clock_read_ = true;
            const ScrobLogin& l = use().login[s];
            int64_t t = utc(f.wall);
            HttpRequest r = base(now, false);
            if (s == kScrobLastFm) {
                r.url = scrob_lastfm_read(o_.lastfm, l.user, l.key, t, t);
            } else {
                r.url = scrob_lb_read(o_.lb, l.user, t, 1);
                r.headers.emplace_back("Authorization", "Token " + trim(l.secret));
            }
            submit(now, std::move(r), std::make_shared<Drop>(), Kind::Clock, s);
            return;
        }
        if (!win_.own_ready) {
            for (size_t i : batch) {
                const ScrobListen& l = win_.e[i].l;
                scrob_own_add(own_[s], {win_.log, l.seq, l.start_s, scrob_fold(l.artist), scrob_fold(l.title),
                                        ScrobOwnKind::Sent}, utc(f.wall));
            }
            win_.own_fails = own_failed_->load();
            save_own(true);
            win_.own_ready = true;
        }
        if (!own_landed())
            return;
        own_doubt();
        if (own_failed_->load() != win_.own_fails) {
            st_.svc[s].retry_at = std::max(st_.svc[s].retry_at, f.wall + kScrobBackoffS);
            first_rise_ = true;
            close_window(now, false);
            save_state();
            return;
        }
        if (!may_request(now, f) || now < next_at_[s] || st_.svc[s].retry_at > f.wall)
            return;
        std::vector<ScrobListen> ls;
        for (size_t i : batch)
            ls.push_back(win_.e[i].l);
        const ScrobLogin& l = use().login[s];
        HttpRequest r = base(now, true);
        r.method = "POST";
        if (s == kScrobLastFm) {
            r.url = o_.lastfm;
            r.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
            r.body = scrob_lastfm_form(ls, l.key, l.api_secret, l.secret);
        } else {
            r.url = o_.lb + "/1/submit-listens";
            r.headers.emplace_back("Authorization", "Token " + trim(l.secret));
            r.headers.emplace_back("Content-Type", "application/json");
            r.body = scrob_lb_body(ls, o_.version);
        }
        submit(now, std::move(r), std::make_shared<ScrobPostSink>(s == kScrobLastFm), Kind::Post, s);
        req_.batch = batch;
        req_.seg_a = a;
        req_.seg_b = b;
        req_.last = win_.e[b - 1].seq;
        for (size_t i : batch)
            req_.seqs.push_back(win_.e[i].seq);
        return;
    }
    win_.sending = false;
    win_.checked = false;
    if (win_.retry_s >= 0) {
        backoff(s, f.wall, win_.retry_s);
        win_.retry_s = -1;
        save_state();
        close_window(now, false);
        return;
    }
    win_.svc++;
}

void ScrobSend::got_read(int64_t now, const ScrobFacts& f, const NetDone& d, const std::shared_ptr<NetSink>& sink)
{
    if (!win_.open || req_.gen != win_.gen || !win_.checking)
        return;
    int s = req_.svc;
    const ScrobReadSink& rs = *std::static_pointer_cast<ScrobReadSink>(sink);
    ScrobRead r = scrob_read_result(d, rs, s == kScrobLastFm);
    if (r == ScrobRead::Ok) {
        win_.check.page(rs);
        read_ask(now, f);
        return;
    }
    if (r == ScrobRead::Permanent) {
        check_off_[s] = true;
        fprintf(stderr, "funeos: scrobble %s check off this boot: %s %d\n", kSvcName[s],
                d.result != NetResult::Ok ? "over cap" : rs.has_error ? "error" : rs.rising ? "order" : "http",
                rs.has_error ? (int)rs.error : d.resp.status);
        win_.verdict.assign(win_.e.size(), ScrobVerdict::Send);
        after_check(now, f, ScrobRead::Permanent);
        return;
    }
    win_.check.failed();
    win_.retry_s = api_wait_s(d.resp, s == kScrobListenBrainz);
    after_check(now, f, r);
}

void ScrobSend::got_post(int64_t now, const ScrobFacts& f, const NetDone& d, const std::shared_ptr<NetSink>& sink)
{
    int s = req_.svc;
    ScrobPostOut out =
        s == kScrobLastFm ? scrob_lastfm_result(d, *std::static_pointer_cast<ScrobPostSink>(sink)) : scrob_lb_result(d);
    ScrobMarks& m = marks(req_.log);
    ScrobSvcState& v = st_.svc[s];
    bool live = win_.open && req_.gen == win_.gen && win_.sending;
    bool unsure = d.result != NetResult::Ok && d.wrote;
    switch (out.r) {
    case ScrobSent::Ok:
        m.sent[s] = std::max(m.sent[s], req_.last);
        m.unsure[s].erase(std::remove_if(m.unsure[s].begin(), m.unsure[s].end(),
                                         [&](uint32_t q) { return q <= m.sent[s]; }),
                          m.unsure[s].end());
        v.holds = 0;
        v.backoff = 0;
        v.retry_at = 0;
        if (live) {
            for (uint32_t q : req_.seqs)
                win_.sent_bits[q] |= (uint8_t)(1u << s);
            win_.segs.pop_front();
            win_.own_ready = false;
        }
        if (!out.ignored.empty()) {
            std::string codes;
            for (const std::string& c : out.ignored)
                codes += (codes.empty() ? "" : " ") + c;
            fprintf(stderr, "funeos: scrobble lastfm %zu ignored, codes %s\n", out.ignored.size(), codes.c_str());
        }
        log_event("funeos: scrobble %s %zu sent, up to %u\n", kSvcName[s], req_.seqs.size(), req_.last);
        save_state();
        return;
    case ScrobSent::Skip:
        if (live && req_.batch.size() > 1) {
            size_t at = req_.batch[req_.batch.size() / 2];
            win_.segs.pop_front();
            win_.segs.push_front({at, req_.seg_b});
            win_.segs.push_front({req_.seg_a, at});
            win_.own_ready = false;
            return;
        }
        m.sent[s] = std::max(m.sent[s], req_.last);
        if (live) {
            win_.segs.pop_front();
            win_.own_ready = false;
        }
        fprintf(stderr, "funeos: scrobble %s skipped seq %u, code %d\n", kSvcName[s], req_.last, out.code);
        save_state();
        return;
    case ScrobSent::NotSent:
        log_event("funeos: scrobble %s not sent\n", kSvcName[s]);
        again_at_ = now + kScrobBackoffS * 1000;
        first_rise_ = true;
        break;
    case ScrobSent::Retry:
        backoff(s, f.wall, out.wait_s);
        if (unsure)
            mark_unsure(f.wall);
        fprintf(stderr, "funeos: scrobble %s retry in %lld s%s\n", kSvcName[s], (long long)(v.retry_at - f.wall),
                unsure ? ", outcome unknown" : "");
        save_state();
        break;
    case ScrobSent::Reauth:
    case ScrobSent::Key:
        refuse(s, req_.dev, req_.rev);
        fprintf(stderr, "funeos: scrobble %s refused, %s %d\n", kSvcName[s], out.r == ScrobSent::Key ? "key" : "login",
                out.code);
        save_state();
        break;
    case ScrobSent::Hold:
        backoff(s, f.wall, out.wait_s);
        if (++v.holds >= kScrobHolds) {
            park(s, req_.dev, req_.rev, f.wall + kScrobParkS);
            v.holds = 0;
            fprintf(stderr, "funeos: scrobble %s parked for 24 h, code %d\n", kSvcName[s], out.code);
        }
        save_state();
        break;
    }
    if (live)
        close_window(now, false);
}

void ScrobSend::got(int64_t now, const ScrobFacts& f, NetDone& d, std::shared_ptr<NetSink> sink)
{
    if (d.id != req_.id)
        return;
    Kind k = req_.kind;
    if (k == Kind::Post)
        got_post(now, f, d, sink);
    else if (k == Kind::Read)
        got_read(now, f, d, sink);
    else if (k == Kind::Probe)
        log_event("funeos: scrobble probe %s, http %d\n", net_result_name(d.result), d.resp.status);
    else if (k == Kind::Clock)
        log_event("funeos: scrobble clock read %s, http %d\n", net_result_name(d.result), d.resp.status);
    req_ = Req();
    if (k == Kind::Probe)
        bringup_end(now, true);
}

void ScrobSend::step(int64_t now, const ScrobFacts& f)
{
    if (req_.id)
        return;
    bool moved = f.key != win_.key || (f.mtp && win_.placed) || o_.log->store().stamp_gen() != win_.stamps ||
                 win_.dev != device_in_use() || win_.rev != set_rev();
    bool stop = quiet_ || f.defer || !usable(f.wall) || !f.timed || moved ||
                (!win_.pass && (win_.bringup ? !bring_.on : !f.up));
    if (stop) {
        close_window(now, false);
        return;
    }
    while (win_.svc < kScrobSvcs) {
        int s = kOrder[win_.svc];
        ScrobMarks& m = marks(win_.log);
        if (!(use().enabled >> s & 1) || m.sent[s] >= win_.e.back().seq) {
            win_.svc++;
            win_.checked = win_.sending = win_.checking = false;
            continue;
        }
        if (st_.svc[s].retry_at > f.wall) {
            close_window(now, false);
            return;
        }
        int svc = win_.svc;
        if (!win_.checked)
            begin_check(now, f);
        else if (win_.checking)
            read_ask(now, f);
        else if (win_.sending)
            next_segment(now, f);
        if (!win_.open || req_.id || win_.svc == svc)
            return;
    }
    const ScrobMarks& m = marks(win_.log);
    bool all = use().enabled != 0;
    for (int s = 0; s < kScrobSvcs; s++)
        if ((use().enabled >> s & 1) && m.sent[s] < win_.e.back().seq)
            all = false;
    if (all)
        ack_window(now, f);
    else
        close_window(now, false);
}

void ScrobSend::tick(int64_t now, const ScrobFacts& f)
{
    if (timed_ && f.timed && f.wall < wall_ - kScrobWallDropS)
        clamp_owed_ = true;
    wall_ = f.wall;
    timed_ = f.timed;
    phone_ = f.phone;
    key_ = f.key;
    poll_jobs();
    if (!loaded_) {
        if (!load_ || (o_.persist && load_seq_ && o_.persist->done_below() <= load_seq_))
            return;
        load_done(now, f);
        if (!loaded_)
            return;
    }
    for (;;) {
        std::pair<NetDone, std::shared_ptr<NetSink>> d;
        {
            std::lock_guard<std::mutex> l(box_->mu);
            if (box_->done.empty())
                break;
            d = std::move(box_->done.front());
            box_->done.pop_front();
        }
        got(now, f, d.first, std::move(d.second));
    }
    if (own_[0].from_s == INT64_MAX / 2 && f.timed) {
        for (ScrobOwnRec& r : own_)
            r.from_s = utc(f.wall);
        save_own(false);
    }
    if (f.timed) {
        bool stamped = clamp_owed_;
        if (clamp_owed_)
            clamp(f.wall);
        clamp_owed_ = false;
        for (ScrobMarks& m : st_.logs) {
            for (int s = 0; s < kScrobSvcs; s++)
                if (!m.unsure[s].empty() && !m.unsure_at[s]) {
                    m.unsure_at[s] = f.wall;
                    stamped = true;
                }
            if (m.served && !m.until_s) {
                m.until_s = f.wall + kScrobLeaseS;
                stamped = true;
            }
        }
        if (stamped)
            save_state();
    }
    if (req_.id && !req_.cancelled && now >= req_.deadline) {
        o_.net->cancel(req_.id);
        req_.cancelled = true;
        req_.orphan = now + kScrobOrphanMs;
        again_at_ = now + kScrobBackoffS * 1000;
        first_rise_ = true;
        mark_unsure(f.wall);
        fprintf(stderr, "funeos: scrobble %s request past its deadline, cancelled\n", kSvcName[req_.svc]);
        if (bring_.on)
            bringup_end(now, true);
    }
    if (req_.id && req_.cancelled && win_.open && now >= req_.orphan)
        close_window(now, false);
    if (set_.rev && f.phone_known && f.phone != set_.phone)
        wipe(f.phone.empty() ? "no companion phone" : "companion phone changed");
    own_doubt();
    uint32_t dn = dev_failed_->load();
    if (dn != dev_failed_seen_) {
        dev_failed_seen_ = dn;
        fprintf(stderr, "funeos: scrobble device login write failed\n");
    }
    if (set_.rev && f.timed && !auth_job_ && (stamp_owed_ || !set_.confirmed_s || set_.confirmed_s > f.wall)) {
        set_.confirmed_s = f.wall;
        stamp_owed_ = false;
        write_set(set_);
    }
    if (set_.rev && f.timed && set_.confirmed_s && f.wall - set_.confirmed_s > kScrobConfirmDays * kDayS)
        wipe("not confirmed in 30 days");
    if (reader_ && !f.reader) {
        bool any = false;
        for (ScrobMarks& m : st_.logs)
            if (m.served) {
                m.until_s = f.timed ? f.wall + kScrobLeaseS : 0;
                any = true;
            }
        if (any)
            save_state();
    }
    reader_ = f.reader;
    if (f.up && !was_up_) {
        up_since_ = now;
        first_rise_ = true;
        clock_read_ = false;
        again_at_ = 0;
        if (bring_.on)
            bring_.linked = true;
        if (st_.fails) {
            st_.fails = 0;
            save_state();
        }
    }
    if (!f.up)
        up_since_ = -1;
    was_up_ = f.up;
    if (o_.log && (o_.log->store().newest() != newest_ || f.mtp != mtp_ || f.key != walked_key_)) {
        newest_ = o_.log->store().newest();
        mtp_ = f.mtp;
        walked_key_ = f.key;
        dirty_ = true;
    }
    if (bring_.on) {
        bool cut = f.storage || f.defer || (quiet_ && !form_ && !f.fetch) || f.bt_audio;
        if (!bring_.linked && now - bring_.at >= kScrobJoinMs) {
            bringup_end(now, false);
        } else if (now - bring_.at >= kScrobBringupMs) {
            if (req_.id && !req_.cancelled) {
                o_.net->cancel(req_.id);
                req_.cancelled = true;
                req_.orphan = req_.deadline + kScrobOrphanMs;
                mark_unsure(f.wall);
            }
            bringup_end(now, true);
        } else if (cut && (!req_.id || f.storage)) {
            bringup_end(now, bring_.linked);
        } else if (!f.idle_long && !req_.id) {
            bringup_end(now, bring_.linked);
        }
        if (bring_.on && bring_.linked && !f.ring && bring_.ring_from < 0)
            bring_.ring_from = now;
        if (bring_.on && f.ring)
            bring_.ring_from = -1;
    }
    if (stamp_wait_) {
        dirty_ = true;
        if (!bring_.on || o_.log->store().landed() >= stamp_wait_)
            stamp_wait_ = 0;
    }
    if (win_.open) {
        step(now, f);
        return;
    }
    if (req_.id)
        return;
    if (bring_.on && bring_.linked && probe_ && !(quiet_ && !form_)) {
        if (!probe_sent_ && o_.net && o_.net->up() && !o_.net->down()) {
            probe_sent_ = true;
            HttpRequest r = base(now, false);
            r.url = o_.lastfm + "?method=track.scrobble&format=json";
            submit(now, std::move(r), std::make_shared<Drop>(), Kind::Probe, kScrobLastFm);
        }
        return;
    }
    bool creds = usable(f.wall) && f.timed && !f.defer && !quiet_;
    if (creds && (dirty_ || now >= walk_at_))
        walk(now, f);
    if (!creds) {
        win_cand_.clear();
        sendable_ = 0;
        dirty_ = true;
    }
    if (bring_.on && bring_.linked && !creds) {
        bringup_end(now, true);
        return;
    }
    if (creds && !win_cand_.empty() && !sendable_) {
        if (open_window(now, f)) {
            win_.pass = true;
            step(now, f);
        }
        return;
    }
    if (creds && sendable_ && (path1_due(now, f) || (bring_.on && bring_.linked && f.up))) {
        bool bringing = bring_.on;
        if (open_window(now, f)) {
            win_.bringup = bringing;
            step(now, f);
        }
        return;
    }
    if (bring_.on && bring_.linked && !sendable_ && !stamp_wait_) {
        bringup_end(now, true);
        return;
    }
    if (bringup_due(now, f))
        bringup_start(now, f);
}

int64_t ScrobSend::due(int64_t now) const
{
    if (!loaded_)
        return now + kScrobPollMs;
    int64_t w = -1;
    auto take = [&](int64_t t) {
        if (t > now && (w < 0 || t < w))
            w = t;
    };
    auto at_wall = [&](int64_t s) { return now + (s - wall_) * 1000; };
    if (req_.id)
        take(req_.cancelled ? req_.orphan : req_.deadline);
    if (bring_.on) {
        take(bring_.at + (bring_.linked ? kScrobBringupMs : kScrobJoinMs));
        if (bring_.ring_from >= 0)
            take(bring_.ring_from + kScrobRingWaitMs);
    }
    if (win_.open && !req_.id)
        take(std::max(next_at_[kOrder[std::min(win_.svc, kScrobSvcs - 1)]], now + kScrobStepMs));
    if (!win_.open && !req_.id && usable(wall_)) {
        take(dirty_ ? now + kScrobPollMs : walk_at_);
        if (sendable_) {
            if (up_since_ >= 0)
                take(up_since_ + kScrobSettleMs);
            take(again_at_);
            if (head_at_ >= 0)
                take(head_at_ + kScrobWaitMs);
            take(at_wall(st_.bringup_s + gap()));
            for (int s = 0; s < kScrobSvcs; s++)
                take(at_wall(st_.svc[s].retry_at));
        }
    }
    if (!win_.open && !req_.id && !bring_.on && (fetch_ || form_))
        take(at_wall(st_.bringup_s + gap()));
    if (auth_job_)
        take(now + 50);
    return w;
}

}
