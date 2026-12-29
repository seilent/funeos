#include "arts.h"

#include <cstdio>
#include <utility>

#include "../lib/art.h"
#include "../lib/arttake.h"
#include "../lib/util.h"

namespace fd {

bool SyncArts::copied(const SyncPass& p, std::string& why)
{
    ArtIn& in = *p.art;
    if (in.want || in.copied || in.copy_to.empty())
        return true;
    if (id_ != p.id || !copy_) {
        WebCards* s = store_(in.area);
        if (!s) {
            why = "not written";
            return false;
        }
        WebTrashPut q;
        q.path = in.copy_to;
        q.text = in.copy_text;
        q.from = in.copy_from;
        q.size = in.copy_from.empty() ? in.copy_text.size() : in.copy_size;
        q.crc = in.copy_from.empty() ? crc32(in.copy_text.data(), in.copy_text.size()) : in.copy_crc;
        id_ = p.id;
        copy_ = s->put_trash(std::move(q));
        return false;
    }
    if (!copy_->ready())
        return false;
    std::shared_ptr<WebCardJob> job = std::exchange(copy_, nullptr);
    if (job->code) {
        bool waits = job->code == proto::err::busy || job->code == proto::err::noCard;
        why = waits ? "hold" : job->code == proto::err::noSpace ? "trash full" : "not written";
        if (!waits)
            fprintf(stderr, "funeos: sync: %s not copied to the trash: %s\n", in.copy_to.c_str(), job->text.c_str());
        return false;
    }
    in.copied = true;
    return true;
}

std::shared_ptr<Took> SyncArts::take(const SyncPass& p, std::string& why)
{
    if (!copied(p, why))
        return nullptr;
    LrcJob j;
    j.kind = LrcJob::Take;
    j.in = p.art;
    art_.lyrics(std::move(j));
    return {p.art, &p.art->took};
}

}
