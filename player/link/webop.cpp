#include "webop.h"

#include "proto.h"

namespace fd {

LinkOp link_web_op(uint8_t type)
{
    namespace m = proto::msg;
    switch (type) {
    case m::HELLO:
    case m::PING:
        return LinkOp::open;
    case m::WEB_PAIR_BEGIN:
    case m::WEB_PAIR_END:
    case m::WEB_AUTH:
    case m::WEB_LOGIN_INFO:
    case m::WEB_LOGIN_BEGIN:
    case m::WEB_LOGIN_END:
        return LinkOp::pending;
    case m::WEB_ACCOUNT:
        return LinkOp::account;
    case m::LIB_GET:
    case m::QP_GET:
    case m::TRACK_INFO:
    case m::ART_GET:
    case m::LYR_GET:
    case m::CARD_LIST:
    case m::STORAGE_GET:
    case m::TRASH_LIST:
    case m::TAG_GET:
    case m::CARD_DATA:
    case m::WEB_SCROB_GET:
        return LinkOp::read;
    case m::TRANSPORT:
    case m::VOLUME:
    case m::PLAY:
    case m::QUEUE_OP:
    case m::ACTION:
    case m::QP_PIN:
    case m::LYR_OFFSET:
    case m::SET:
    case m::DRAFT:
    case m::EQ_SET:
    case m::EQ_PRESET:
    case m::PL_EDIT:
    case m::LRC_PUT:
    case m::LRC_DEL:
    case m::DEV_NAME:
    case m::LIB_DELETE:
    case m::CARD_OP:
    case m::CARD_PLAN:
    case m::CARD_PUT:
    case m::CARD_MARK:
    case m::CARD_END:
    case m::WEB_PLAY:
    case m::WEB_PLAYED:
    case m::WEB_PLAY_END:
    case m::WEB_SCROB_LASTFM:
    case m::WEB_SCROB_LB:
    case m::WEB_SCROB_OUT:
    case m::LOGS_GET:
    case m::CARD_GET:
    case m::PHOTO_GET:
    case m::TAG_SET:
    case m::TAG_FIND:
    case m::TAG_SONGS:
    case m::SYNC_INFO:
    case m::SYNC_CFG:
    case m::SYNC_RUN:
    case m::ADDR_OP:
        return LinkOp::sealed;
    default:
        return LinkOp::refused;
    }
}

bool link_comp_op(uint8_t type)
{
    namespace m = proto::msg;
    switch (type) {
    case m::WEB_PAIR_BEGIN:
    case m::WEB_PAIR_END:
    case m::WEB_AUTH:
    case m::WEB_SEALED:
    case m::WEB_ACCOUNT:
    case m::WEB_LOGIN_INFO:
    case m::WEB_LOGIN_BEGIN:
    case m::WEB_LOGIN_END:
    case m::DEV_NAME:
    case m::STORAGE_GET:
    case m::CARD_LIST:
    case m::TRASH_LIST:
    case m::CARD_OP:
    case m::CARD_PLAN:
    case m::CARD_PUT:
    case m::CARD_DATA:
    case m::CARD_MARK:
    case m::CARD_END:
    case m::WEB_PLAY:
    case m::WEB_PLAYED:
    case m::WEB_PLAY_END:
    case m::WEB_REMOTE:
    case m::WEB_SCROB_GET:
    case m::WEB_SCROB_LASTFM:
    case m::WEB_SCROB_LB:
    case m::WEB_SCROB_OUT:
    case m::WEB_SCROB:
    case m::CARD_GET:
    case m::PHOTO_GET:
    case m::TAG_GET:
    case m::TAG_SET:
    case m::TAG_STATE:
    case m::TAG_FIND:
    case m::TAG_SONGS:
    case m::SYNC_STATE:
    case m::SYNC_GROUP:
    case m::SYNC_LIST:
    case m::SYNC_GET:
    case m::SYNC_DONE:
    case m::SYNC_INFO:
    case m::SYNC_CFG:
    case m::SYNC_VIEW:
    case m::ADDR_LIST:
    case m::ADDR_OP:
        return false;
    default:
        return true;
    }
}

const char* link_gate(bool web, uint8_t type, bool authed, bool sealed)
{
    if (!web)
        return link_comp_op(type) ? nullptr : "refused";
    switch (link_web_op(type)) {
    case LinkOp::open:
        return nullptr;
    case LinkOp::pending:
        return !authed && !sealed ? nullptr : kLinkNotOnWeb;
    case LinkOp::account:
        return authed ? kLinkNotOnWeb : sealed ? nullptr : kLinkNotSealed;
    case LinkOp::read:
        return authed ? nullptr : kLinkNotAuthed;
    case LinkOp::sealed:
        return !authed ? kLinkNotAuthed : sealed ? nullptr : kLinkNotSealed;
    default:
        return kLinkNotOnWeb;
    }
}

}
