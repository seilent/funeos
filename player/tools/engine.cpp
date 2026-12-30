#include <atomic>
#include <memory>

#include "../audio/src/aac.h"
#include "../audio/src/alac.h"
#include "../audio/src/ape_core.h"
#include "../audio/src/ape_core_neon.h"
#include "../audio/src/beat.h"
#include "../audio/src/caf.h"
#include "../audio/src/chunks.h"
#include "../audio/src/decoder.h"
#include "../audio/src/dither.h"
#include "../audio/src/dsd512fir.h"
#include "../audio/src/dsdrate.h"
#include "../audio/src/engine.h"
#include "../audio/src/eq.h"
#include "../audio/src/filterrow.h"
#include "../audio/src/format.h"
#include "../audio/src/fxport.h"
#include "../audio/src/fxstage.h"
#include "../audio/src/jack.h"
#include "../audio/src/live.h"
#include "../audio/src/loud.h"
#include "../audio/src/mp4.h"
#include "../audio/src/pipesink.h"
#include "../audio/src/prefetch.h"
#include "../audio/src/queue.h"
#include "../audio/src/ratestage.h"
#include "../audio/src/resample.h"
#include "../audio/src/ring.h"
#include "../audio/src/seekidx.h"
#include "../audio/src/session.h"
#include "../audio/src/sink.h"
#include "../audio/src/source.h"
#include "../audio/src/startpace.h"
#include "../audio/src/state.h"
#include "../audio/src/stretch.h"
#include "../audio/src/thread.h"
#include "../audio/src/tube.h"
#include "../audio/src/waker.h"
#include "../audio/src/width.h"
#include "../audio/src/xfeed.h"
#include "../board/kinds.h"
#include "../core/crashpath.h"
#include "../core/ifaces.h"
#include "../core/jpeg.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/memledger.h"
#include "../core/monocond.h"
#include "../core/plat.h"
#include "../core/plat_linux.h"
#include "../lib/arena.h"
#include "../lib/artfs.h"
#include "../lib/artid.h"
#include "../lib/artkeys.h"
#include "../lib/artstore.h"
#include "../lib/cards.h"
#include "../lib/crc.h"
#include "../lib/cue.h"
#include "../lib/fetchtab.h"
#include "../lib/fileframe.h"
#include "../lib/flacseek.h"
#include "../lib/folders.h"
#include "../lib/hold.h"
#include "../lib/index.h"
#include "../lib/jpegio.h"
#include "../lib/kana.h"
#include "../lib/library.h"
#include "../lib/logseam.h"
#include "../lib/lrc.h"
#include "../lib/lrcform.h"
#include "../lib/lrcstore.h"
#include "../lib/m3u.h"
#include "../lib/md5.h"
#include "../lib/ogg.h"
#include "../lib/persist.h"
#include "../lib/playlists.h"
#include "../lib/playlog.h"
#include "../lib/render.h"
#include "../lib/scan.h"
#include "../lib/search.h"
#include "../lib/section.h"
#include "../lib/shelf.h"
#include "../lib/sizeword.h"
#include "../lib/tags.h"
#include "../lib/tagsave.h"
#include "../lib/tagwrite.h"
#include "../lib/treefs.h"
#include "../lib/treepass.h"
#include "../lib/uni.h"
#include "../lib/unitab.h"
#include "../lib/util.h"

namespace {

class NoMixer : public fa::Mixer {
public:
    bool get_volume(int& left, int& right) override
    {
        left = right = 0;
        return true;
    }
    bool set_volume(int) override { return true; }
    bool get_mute(bool& on) override
    {
        on = false;
        return true;
    }
    bool set_mute(bool) override { return true; }
    bool set_port(int) override { return true; }
    bool set_filter(int) override { return true; }
    bool set_dop(bool) override { return true; }
    bool set_dre(bool) override { return true; }
    bool has_dre() const override { return false; }
    bool set_nos(bool) override { return true; }
    bool has_nos() const override { return false; }
    bool has_full_scale() const override { return false; }
    bool set_full_scale(int) override { return true; }
    void set_balance(int) override {}
};

void use()
{
    fa::NullSink sink;
    NoMixer mixer;
    fa::Engine eng(&sink, &mixer);
    fa::PlayQueue q;
    fa::Session s(&eng, &q);
    fd::Library lib;
    fd::ScanOptions o{"/", "/", "/", false, ~0ull};
    fd::ScanStats st;
    std::atomic<int> found{0};
    fd::scan_library(o, nullptr, nullptr, &found, st);
    fd::ArtistStore art;
    art.open("/", 0, 0, 1, 0);
}

}

int main(int argc, char**)
{
    void (*volatile run)() = use;
    if (argc > 1)
        run();
    return 0;
}
