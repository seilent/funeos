#pragma once
#include <functional>
#include <string>

#include "../lib/artid.h"
#include "../lib/shelf.h"
#include "owner.h"

namespace fd {

class ShelfReader : public ShelfParser {
public:
    ShelfReader(ReadBase& base, std::string run_dir);

    std::function<bool(const ArtSource&, const uint32_t*)> keep;
    const char* rules() const override;
    ShelfGot read(const std::string& path, ShelfRow& row, const std::function<ShelfStop()>& stop) override;

private:
    ShelfGot run(const std::string& path, const ReadBook& book, bool cover, ShelfRow& row,
                 const std::function<ShelfStop()>& stop, std::string& cut);

    ReadBase& base_;
    ReadOwner owner_;
    std::string run_;
};

}
