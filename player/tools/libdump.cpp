#include <cstdio>
#include <string>

#include "../lib/index.h"

int main(int argc, char** argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: funeos-libdump DATA_DIR\n");
        return 2;
    }
    std::string err;
    std::shared_ptr<const fd::Snapshot> s = fd::Snapshot::load(argv[1], &err);
    if (!s) {
        fprintf(stderr, "funeos-libdump: %s/%s: %s\n", argv[1], fd::kLibFile, err.c_str());
        return 1;
    }
    printf("version %u tracks %u albums %u artists %u\n", s->head().version, s->tracks(), s->albums(), s->artists());
    for (uint32_t i = 0; i < s->albums(); i++) {
        const fd::LibAlbum& a = s->album(i);
        std::string art = a.art_track == fd::kNone ? "-" : a.art_name == fd::kNone ? "embedded" : s->str(a.art_name);
        printf("album\t%s\t%s\t%s\t%u\t%u\t%s\n", s->str(a.title), s->str(a.artist), s->str(a.scope), a.count, a.year,
               art.c_str());
    }
    for (uint32_t i = 0; i < s->tracks(); i++) {
        fd::PathRec pr;
        if (!s->path(i, pr)) {
            fprintf(stderr, "funeos-libdump: track %u has no path\n", i);
            return 1;
        }
        const fd::LibAlbum& a = s->album(s->track(i).album);
        printf("track\t%016llx\t%s\t%s\t%s\t%s\n", (unsigned long long)s->track(i).id, pr.path.c_str(),
               s->str(a.title), s->str(a.artist), s->str(a.scope));
    }
    return 0;
}
