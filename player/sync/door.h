#pragma once
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#include "consent.h"
#include "engine.h"
#include "land.h"

namespace fd {

struct SyncDoor : SyncSend {
    int fd = -1;
    bool woke = false, failed = false;
    uint32_t gen = 0, scans = 0;
    SyncServe sent;
    std::string waits;
    SyncDesk desk;
    SyncConsent consent;
    std::unique_ptr<SyncLand> land;
    std::mutex library_mu;
    std::shared_ptr<const Snapshot> songs;
    std::unique_ptr<SyncEngine> engine;

    ~SyncDoor() override
    {
        engine.reset();
        land.reset();
        if (fd >= 0)
            close(fd);
    }
    void order(SyncOrder c) override
    {
        if (engine)
            engine->order(std::move(c));
    }
    bool start(SyncEngineOptions o, SyncLandOptions l, std::string& err)
    {
        if (mkdir(o.dir.c_str(), 0700) != 0 && errno != EEXIST)
            fprintf(stderr, "funeos: %s not made: %s\n", o.dir.c_str(), strerror(errno));
        fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (fd < 0)
            err = strerror(errno);
        o.wake = [this] {
            uint64_t one = 1;
            (void)!write(fd, &one, sizeof one);
        };
        desk.wake_main = o.wake;
        desk.wake_pump = [this] {
            if (engine)
                engine->nudge();
        };
        o.library = [this] {
            std::lock_guard<std::mutex> l(library_mu);
            return songs;
        };
        o.desk = &desk;
        o.consent = l.consent = &consent;
        if (err.empty()) {
            land = std::make_unique<SyncLand>(desk, std::move(l));
            engine = std::make_unique<SyncEngine>(std::move(o));
            if (engine->start(err))
                return true;
        }
        fprintf(stderr, "funeos: device sync not started: %s\n", err.c_str());
        engine.reset();
        land.reset();
        if (fd >= 0)
            close(std::exchange(fd, -1));
        failed = true;
        return false;
    }
    void stop()
    {
        if (engine)
            engine->stop();
        if (land)
            land->stop();
    }
    void drain()
    {
        uint64_t n = 0;
        (void)!read(fd, &n, sizeof n);
        woke = true;
    }
    bool take(SyncView& v)
    {
        uint32_t to = std::exchange(woke, false) ? engine->view_gen() : gen;
        if (to == gen)
            return false;
        gen = to;
        v = engine->view();
        return true;
    }
    void serve(const SyncServe& s)
    {
        consent.page(s.front);
        if (s.on == sent.on && s.open == sent.open && s.page == sent.page && s.visible == sent.visible &&
            s.ip == sent.ip && s.dev == sent.dev && s.to_area == sent.to_area && s.name == sent.name && s.board == sent.board && s.unit == sent.unit)
            return;
        sent = s;
        SyncOrder c;
        c.serve = s;
        engine->order(std::move(c));
    }
    void library(std::shared_ptr<const Snapshot> s)
    {
        std::lock_guard<std::mutex> l(library_mu);
        songs.swap(s);
    }
    void wait(const std::string& why)
    {
        if (why == waits)
            return;
        waits = why;
        SyncOrder c;
        c.act = SyncAct::Waits;
        c.text = why;
        engine->order(std::move(c));
    }
};

}
