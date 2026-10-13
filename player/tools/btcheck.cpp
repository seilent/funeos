#include <cstdio>
#include <cstdlib>
#include <poll.h>
#include <string>

#include "../bt/bt.h"
#include "../core/log.h"

using namespace fd;

namespace {

const char* role_name(BtRole r) { return r == BtRole::Receiver ? "receiver" : "headphones"; }

void show(const BtModel& m, int64_t t0)
{
    std::string u;
    for (auto& s : m.uuids)
        u += s.substr(4, 4) + " ";
    printf("%6lld ms up %d off %d switching %d role %s powered %d adapter %s uuids [%s] devices %zu pcms %zu\n",
           (long long)(bt_now_ms() - t0), m.up, m.off, m.switching, role_name(m.role), m.powered, m.address.c_str(),
           u.c_str(), m.devices.size(), m.pcms.size());
}

}

int main(int argc, char** argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: funeos-btcheck TOOL SECONDS [SWITCHES]\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    log_info_set(true);
    BtOptions o;
    o.tool = argv[1];
    o.settings.live = true;
    int secs = atoi(argv[2]), switches = argc > 3 ? atoi(argv[3]) : 0;
    Bt bt(o);
    if (!bt.start())
        return 1;
    int64_t t0 = bt_now_ms(), end = t0 + secs * 1000LL;
    BtModel m;
    bool was_up = false;
    int done = 0, ups = 0;
    while (bt_now_ms() < end) {
        pollfd p = {bt.event_fd(), POLLIN, 0};
        poll(&p, 1, 200);
        if (bt.take(m)) {
            show(m, t0);
            if (m.up && !was_up) {
                ups++;
                if (done < switches) {
                    BtCommand c;
                    c.type = BtCommand::Role;
                    c.role = m.role == BtRole::Receiver ? BtRole::Headphones : BtRole::Receiver;
                    bt.post(c);
                    done++;
                }
            }
            was_up = m.up;
        }
        BtEvent e;
        while (bt.take(e))
            printf("%6lld ms event %d %s %d\n", (long long)(bt_now_ms() - t0), (int)e.type, e.path.c_str(), e.volume);
    }
    printf("RESULT btcheck ups %d switches %d up %d off %d role %s\n", ups, done, m.up, m.off, role_name(m.role));
    return 0;
}
