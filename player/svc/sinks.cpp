#include "sinks.h"

#include "ipc.h"
#include "manifest.h"

namespace fd {

std::string svc_sink_dir(const std::string& card_dir, const std::string& id) { return card_dir + "/svcsink/" + id; }

std::string svc_lyrics_path(const std::string& card_dir, const std::string& id, uint64_t key)
{
    return lrc_store_path(svc_sink_dir(card_dir, id), svc_track_path(id, key));
}

LrcCode svc_lyrics_put(const std::string& card_dir, const std::string& id, uint64_t key, const std::string& text,
                       int64_t now_s)
{
    if (card_dir.empty() || !svc_id_ok(id))
        return LrcCode::BadValue;
    return lrc_store_put(svc_sink_dir(card_dir, id), svc_track_path(id, key), text, kSvcLyricsCap, now_s);
}

}
