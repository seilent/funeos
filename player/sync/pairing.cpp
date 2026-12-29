#include "pairing.h"

#include <cstring>

#include "../link/frame.h"
#include "../link/webauth.h"
#include "beacon.h"

namespace fd {

std::string sync_side_bytes(const SyncPairSide& s)
{
    std::string o((const char*)s.e.data(), s.e.size()), name = s.name;
    o.append((const char*)s.n.data(), s.n.size());
    o.push_back(s.grouped ? 1 : 0);
    o.append((const char*)s.group.data(), s.group.size());
    o.push_back((char)sync_board_code(s.board));
    name.resize(kSyncNameMax, '\0');
    return o + name;
}

bool sync_side_parse(const std::string& in, SyncPairSide& out)
{
    if (in.size() != kSyncSideBytes)
        return false;
    const char* p = in.data();
    SyncPairSide s;
    memcpy(s.e.data(), p, 32);
    memcpy(s.n.data(), p + 32, 16);
    uint8_t grouped = (uint8_t)p[48], board = (uint8_t)p[65];
    memcpy(s.group.data(), p + 49, 16);
    s.name.assign(p + 66, strnlen(p + 66, kSyncNameMax));
    s.board = sync_board_name(board);
    s.grouped = grouped;
    if (grouped > 1 || (board && s.board.empty()) || web_clean(s.name, kSyncNameMax) != s.name ||
        in != sync_side_bytes(s))
        return false;
    out = s;
    return true;
}

void SyncPairing::clear()
{
    link_wipe(priv_.data(), priv_.size());
    link_wipe(pair_.box.data(), pair_.box.size());
    link_wipe(pair_.confirm.data(), pair_.confirm.size());
    std::string().swap(sealed_);
}

void SyncPairing::end(SyncPairEnd why)
{
    if (step_ == SyncPairStep::Done || step_ == SyncPairStep::Ended)
        return;
    step_ = SyncPairStep::Ended;
    why_ = why;
    if (pressed_ && why != SyncPairEnd::Lost)
        owed_ = !keys_.unkeep();
    clear();
}

bool SyncPairing::fail(SyncPairEnd why)
{
    end(why);
    return false;
}

bool SyncPairing::make(const SyncPairMe& me, SyncPairSide& side)
{
    side.name = web_clean(me.name, kSyncNameMax);
    side.board = sync_board_code(me.board) ? me.board : "";
    side.grouped = me.grouped;
    if (me.grouped)
        side.group = me.group;
    return keys_.ready() && keys_.random(priv_.data(), priv_.size()) && sync_public(priv_, side.e) &&
           keys_.random(side.n.data(), side.n.size());
}

bool SyncPairing::call(const SyncPairMe& me, std::string& out)
{
    if (step_ != SyncPairStep::Idle)
        return false;
    a_side_ = true;
    if (!make(me, a_) || !sync_commit(a_.e, a_.n, commit_))
        return fail(SyncPairEnd::Failed);
    out.assign((const char*)commit_.data(), commit_.size());
    step_ = SyncPairStep::Called;
    return true;
}

bool SyncPairing::called(const SyncPairMe& me, const std::string& in, std::string& out)
{
    if (step_ != SyncPairStep::Idle || in.size() != commit_.size())
        return false;
    memcpy(commit_.data(), in.data(), commit_.size());
    if (!make(me, b_) || !keys_.reply_group(me.grouped ? &me.group : nullptr, b_.group))
        return fail(SyncPairEnd::Failed);
    out = sync_side_bytes(b_);
    step_ = SyncPairStep::Answered;
    return true;
}

bool SyncPairing::agree()
{
    const SyncPairSide& other = them();
    if (!sync_pair_group(b_.grouped ? &b_.group : nullptr, b_, a_, group_))
        return fail(SyncPairEnd::OtherGroup);
    WebKey shared{};
    bool good = web_x25519(priv_.data(), other.e.data(), shared.data()) &&
                sync_pair_keys(shared.data(), a_.e, b_.e, a_.n, b_.n, pair_) &&
                sync_transcript(commit_, b_, a_, transcript_) && sync_sas(a_.e, b_.e, a_.n, b_.n, digits_);
    link_wipe(shared.data(), shared.size());
    link_wipe(priv_.data(), priv_.size());
    if (!good)
        return fail(SyncPairEnd::Failed);
    step_ = SyncPairStep::Digits;
    return true;
}

bool SyncPairing::answered(const std::string& in, std::string& out)
{
    if (step_ != SyncPairStep::Called)
        return false;
    if (!sync_side_parse(in, b_))
        return fail(SyncPairEnd::Failed);
    out = sync_side_bytes(a_);
    return agree();
}

bool SyncPairing::shown(const std::string& in)
{
    WebKey want{};
    if (step_ != SyncPairStep::Answered)
        return false;
    if (!sync_side_parse(in, a_) || !sync_commit(a_.e, a_.n, want) ||
        !web_same(want.data(), commit_.data(), want.size()))
        return fail(SyncPairEnd::Failed);
    return agree();
}

bool SyncPairing::ok(const SyncBox& mine, const std::string& addr, int64_t wall, std::string& out)
{
    if (step_ != SyncPairStep::Digits || pressed_)
        return false;
    SyncBox b = mine;
    b.key = keys_.key();
    b.wall = wall;
    if (!sync_box_seal(pair_, a_side_, transcript_, b, sealed_))
        return fail(SyncPairEnd::Failed);
    addr_ = addr;
    if (wall >= 0) {
        SyncPending p;
        p.keys.box = pair_.box;
        p.keys.confirm = pair_.confirm;
        p.transcript = transcript_;
        p.group = group_;
        p.from_a = !a_side_;
        p.name = them().name;
        p.board = them().board;
        p.addr = addr;
        if (!keys_.keep(p, wall))
            return fail(SyncPairEnd::Failed);
    }
    pressed_ = true;
    out = sealed_;
    return true;
}

bool SyncPairing::box(const std::string& in, const std::function<SyncPairEnd(const SyncBox&)>& good)
{
    if (step_ != SyncPairStep::Digits || has_box_)
        return false;
    SyncBox b;
    WebKey own = keys_.key();
    if (!sync_box_open(pair_, !a_side_, transcript_, in, b) || web_same(b.key.data(), own.data(), own.size()))
        return fail(SyncPairEnd::Failed);
    SyncPairEnd bad = good(b);
    if (bad != SyncPairEnd::None)
        return fail(bad);
    theirs_ = b;
    has_box_ = true;
    return true;
}

bool SyncPairing::settle(int64_t wall)
{
    if (step_ != SyncPairStep::Digits || !pressed_ || !has_box_)
        return false;
    SyncPeer p;
    if (const SyncPeer* was = keys_.peer(theirs_.key))
        p = *was;
    else if (keys_.peers().size() + 1 >= kSyncMembers)
        return fail(SyncPairEnd::Full);
    p.key = theirs_.key;
    p.unit = theirs_.unit;
    p.name = them().name;
    p.board = them().board;
    p.addr = addr_;
    p.box = wall >= 0 ? sealed_ : "";
    p.paired = p.seen = wall;
    if (!keys_.put(p))
        return fail(SyncPairEnd::Failed);
    owed_ = !keys_.unkeep();
    step_ = SyncPairStep::Done;
    clear();
    return true;
}

}
