#include "devtree.h"

#include <cstring>

#include "app.h"
#include "btpage.h"
#include "eqpage.h"
#include "hud.h"
#include "ledpage.h"
#include "pairpage.h"
#include "pulldown.h"
#include "settings.h"
#include "switchwords.h"
#include "usbdacpage.h"
#include "wifipage.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wswitch"

namespace fd {

namespace {

struct VerbCls {
    const char* verb;
    uint16_t cls;
};

const VerbCls kVerbs[] = {
    {"add station", kClsNet},
    {"add to favorites", kClsData | kClsNet},
    {"add to now playing", 0},
    {"add to playlist", 0},
    {"block photo", kClsData | kClsNet},
    {"cancel download", kClsData | kClsNet},
    {"change password", kClsNet},
    {"clear data", kClsData},
    {"clear favorites", kClsData},
    {"clear now playing", kClsData},
    {"delete", kClsData},
    {"delete account", kClsData},
    {"delete playlist", kClsData},
    {"delete station", kClsData},
    {"disconnect", kClsNet},
    {"dislike", kClsData},
    {"download", kClsData | kClsNet},
    {"download again", kClsData | kClsNet},
    {"edit tags", 0},
    {"empty trash", kClsData},
    {"forget", kClsData | kClsBt | kClsNet},
    {"forget all", kClsData | kClsNet},
    {"go to album", 0},
    {"go to artist", 0},
    {"info", 0},
    {"lyrics offset", 0},
    {"move down", kClsData},
    {"move to", kClsData},
    {"move up", kClsData},
    {"new playlist", kClsData},
    {"no password", kClsNet},
    {"open album", 0},
    {"open book", 0},
    {"open playlist", 0},
    {"password", kClsNet},
    {"pick photo", kClsNet},
    {"pin to quickplay", 0},
    {"play", 0},
    {"play from it", kClsBt},
    {"play next", 0},
    {"play to it", kClsBt},
    {"queue", 0},
    {"remove", kClsData},
    {"remove app", kClsData},
    {"remove dislike", kClsData},
    {"remove download", kClsData},
    {"remove downloads", kClsData},
    {"remove from favorites", kClsData | kClsNet},
    {"remove from history", kClsData},
    {"remove from playlist", kClsData},
    {"rename playlist", kClsData},
    {"rename station", kClsData},
    {"reset settings", kClsData},
    {"restart app", kClsSys},
    {"restore all", kClsData},
    {"retry download", kClsData | kClsNet},
    {"shuffle", 0},
    {"sign in", kClsNet},
    {"sign in on phone", kClsNet},
    {"sign out", kClsNet | kClsData},
    {"start over", 0},
    {"type value", kClsVol},
    {"unpin", 0},
    {"unpin from quickplay", 0},
    {"wrong artist", kClsData | kClsNet},
};

const char* const kVerbHeads[] = {"repeat ", "shuffle ", "speed "};

bool is(const char* a, const char* b) { return a && !strcmp(a, b); }

bool begins(const char* a, const char* head) { return a && !strncmp(a, head, strlen(head)); }

uint16_t dismiss(const char* item, const char* word)
{
    if (is(item, word))
        return 0;
    return kClsUnclassed;
}

uint16_t yes_no(const char* item, uint16_t cls) { return is(item, kYes) ? cls : dismiss(item, kNo); }

}

uint16_t DevTree::cls_setting(int key)
{
    using K = SettingsPage::Key;
    switch ((K)key) {
    case K::PowerMenu:
    case K::PowerSuspend:
    case K::PowerRecovery:
#ifdef FD_BOARD_A105
    case K::PowerReboot:
#endif
    case K::Sleep:
    case K::Idle:
    case K::WhenIdle:
    case K::SleepPause:
        return kClsPower;
    case K::UsbMode:
    case K::UsbStorage:
    case K::UsbDebug:
    case K::UsbHost:
    case K::UsbOutput:
    case K::Adb:
    case K::UsbFeedback:
        return kClsUsb;
    case K::Update:
    case K::MinorUpdates:
    case K::Firmware:
    case K::BuiltIn:
    case K::GoBack:
#ifdef FD_BOARD_A105
    case K::RestoreAndroid:
#endif
        return kClsFw;
    case K::Format:
    case K::ImportSettings:
    case K::ExportSettings:
    case K::CopyLogs:
    case K::BootLogo:
    case K::CheckCard:
    case K::EjectCard:
    case K::ClearHistory:
    case K::ClearStats:
    case K::Folders:
    case K::Folder:
    case K::Rescan:
    case K::WebTrash:
    case K::SyncNow:
    case K::SyncDiffer:
    case K::SyncMode:
    case K::SyncRemoves:
    case K::SyncCard:
    case K::SyncWhat:
    case K::SyncBack:
    case K::SyncDate:
    case K::SyncLeave:
    case K::SetupSkip:
    case K::SetupDone:
        return kClsData;
    case K::Wifi:
    case K::Streaming:
    case K::Scrobble:
    case K::LastFm:
    case K::ListenBrainz:
    case K::Service:
    case K::WebUi:
    case K::WebPair:
    case K::WebAccount:
    case K::WebBrowsers:
    case K::DeviceSync:
    case K::SyncAdd:
    case K::SyncPlayers:
    case K::OnlineLyrics:
    case K::OnlinePhotos:
        return kClsNet;
    case K::Apps:
        return kClsData | kClsNet | kClsSys;
    case K::BtCodec:
    case K::BtAudio:
    case K::BtHybrid:
    case K::Companion:
    case K::CompanionPair:
        return kClsBt;
    case K::MaxVolume:
    case K::PowerOnVolume:
    case K::Gain:
    case K::VolumeStep:
    case K::JackOutput:
    case K::JackDetect:
    case K::OutputPriority:
    case K::DsdOutput:
    case K::Eq:
    case K::EarEq:
    case K::Replaygain:
    case K::Normalization:
        return kClsVol;
    case K::HoldAirplane:
        return kClsLock | kClsNet | kClsBt;
    case K::ChargeLimit:
    case K::ChargeSpeed:
        return kClsChg;
    case K::ScreenLock:
    case K::Hold:
    case K::HoldScreen:
    case K::HoldVolume:
    case K::HoldPlay:
    case K::HoldSkip:
    case K::HoldPower:
    case K::HoldLowPower:
    case K::LockKnob:
    case K::OffKeys:
    case K::SwapKeys:
    case K::Remote:
    case K::FourthKey:
        return kClsLock;
#ifdef FD_GL
    case K::Gpu:
#endif
    case K::DateTime:
    case K::SelectDate:
    case K::SelectTime:
    case K::Zone:
    case K::UiStyle:
        return kClsSys;
    case K::None:
    case K::SampleRate:
    case K::Crossfade:
    case K::Background:
    case K::Accent:
    case K::Scale:
    case K::Saver:
    case K::ScreenOff:
    case K::About:
    case K::CardState:
    case K::Version:
    case K::Credit:
    case K::Binary:
    case K::Pcm:
    case K::Balance:
    case K::Filter:
    case K::SaverLyricsScene:
    case K::SaverBlur:
    case K::SaverFps:
    case K::LyricsStyle:
    case K::NoSynced:
    case K::MvStyle:
    case K::ClockFormat:
    case K::BatteryPercent:
    case K::StatusVolume:
    case K::Quickplay:
    case K::ArtistPhoto:
    case K::PlayThrough:
    case K::Resume:
    case K::KeyboardTest:
    case K::Crossfeed:
    case K::Brightness:
    case K::Led:
    case K::Width:
    case K::Tube:
    case K::Bass:
    case K::Dsee:
    case K::DcPhase:
    case K::Vinyl:
    case K::NavBar:
    case K::NavOrder:
    case K::NavButton:
    case K::Gestures:
    case K::AccentOff:
    case K::LedLevel:
    case K::LedIdle:
    case K::LedUpTo48k:
    case K::LedUpTo192k:
    case K::LedHigher:
    case K::LedDsd:
    case K::LedSbc:
    case K::LedAac:
    case K::LedLdac:
    case K::LedPhone:
    case K::LedUsb:
    case K::LedCharging:
    case K::LedIdleLevel:
    case K::LedUpTo48kLevel:
    case K::LedUpTo192kLevel:
    case K::LedHigherLevel:
    case K::LedDsdLevel:
    case K::LedSbcLevel:
    case K::LedAacLevel:
    case K::LedLdacLevel:
    case K::LedPhoneLevel:
    case K::LedUsbLevel:
    case K::LedChargingLevel:
    case K::WebAddress:
    case K::WebConnected:
    case K::SetupStart:
    case K::SetupNext:
    case K::WebChanges:
    case K::CardSpace:
    case K::Artists:
    case K::KernelFix:
    case K::UnitStorage:
    case K::WhatsNew:
    case K::Wb:
    case K::SleepLost:
    case K::ColorScheme:
    case K::DynamicColor:
    case K::NothingPlaying:
    case K::NothingPicture:
    case K::NothingText:
    case K::NothingSubtext:
    case K::NpWhenIdle:
    case K::NpButtons:
    case K::NpHide:
    case K::KanaKeys:
    case K::AccentKeys:
    case K::Keyboard:
    case K::Battery:
    case K::BatteryUsed:
    case K::Books:
    case K::Playlists:
    case K::History:
    case K::Radio:
    case K::Stats:
    case K::StatsSpan:
    case K::StatsTop:
    case K::StatsTime:
    case K::StatsPlays:
    case K::ListenStats:
    case K::StatsRow:
    case K::StatsRowLast:
        return 0;
    case K::Count:
        return kClsUnclassed;
    }
    return kClsUnclassed;
}

uint16_t DevTree::cls_dialog(int kind, const char* item)
{
    using K = App::DialogKind;
    switch ((K)kind) {
    case K::Power:
        switch ((style::PowerRow)style::power_row(item)) {
        case style::PowerRow::ScreenOff:
            return 0;
        case style::PowerRow::Usb:
            return kClsUsb;
        case style::PowerRow::Suspend:
        case style::PowerRow::PowerOff:
        case style::PowerRow::Recovery:
        case style::PowerRow::Restart:
            return kClsPower;
        }
        return kClsUnclassed;
    case K::Usb:
        if (is(item, "usb storage") || is(item, "mtp") || is(item, "usb audio") || is(item, "web ui"))
            return kClsUsb | kClsAsk;
        return dismiss(item, "cancel");
    case K::Leave:
        return yes_no(item, kClsPower | kClsUsb);
    case K::DacLeave:
        return yes_no(item, kClsUsb);
    case K::Update:
        return yes_no(item, kClsFw | kClsAsk);
    case K::Format:
        return is(item, "close") ? 0 : yes_no(item, kClsData);
    case K::Delete:
    case K::DeleteSong:
    case K::DeleteAlbum:
    case K::Check:
    case K::ImportSettings:
    case K::BootLogo:
    case K::SvcClear:
    case K::SvcReset:
    case K::SvcRemove:
    case K::Rebuild:
    case K::AppRemove:
    case K::AppClear:
    case K::AppReset:
    case K::WebDrop:
    case K::WebEmpty:
        return yes_no(item, kClsData);
    case K::EqDelete:
    case K::EqUpdate:
    case K::EqReset:
        return yes_no(item, kClsData | kClsVol);
    case K::WebForgetAll:
    case K::WebLeave:
    case K::SvcSignOut:
    case K::ScrobSignOut:
    case K::WifiForget:
        return yes_no(item, kClsData | kClsNet);
    case K::Discard:
    case K::TagLeave:
        return yes_no(item, 0);
    case K::LyricsNone:
        return 0;
    case K::PairCode:
        return kClsBt | kClsAsk;
    case K::SvcKeys:
    case K::WebPair:
        return kClsNet | kClsAsk;
    case K::SyncAsk:
        return kClsData | kClsNet | kClsAsk;
    case K::AppAsk:
        return kClsData | kClsSys | kClsAsk;
    case K::AppInstall:
        return yes_no(item, kClsData | kClsSys);
    case K::AppError:
        return dismiss(item, "close");
    case K::AppStopped:
        if (is(item, "restart app"))
            return kClsSys | kClsAsk;
        return dismiss(item, "close");
    case K::Keep:
        return is(item, "close player") || is(item, "keep in background") ? kClsSys : kClsUnclassed;
    case K::FwPick:
        return is(item, kYes) || is(item, kNo) ? kClsFw : kClsUnclassed;
    case K::FwWait:
        return is(item, "cancel") ? kClsFw : kClsUnclassed;
    case K::FwKeep:
    case K::BuiltIn:
    case K::GoBack:
        return yes_no(item, kClsFw);
    case K::Recovery:
        return yes_no(item, kClsPower);
    case K::AutoNotice:
        if (is(item, "turn on"))
            return kClsFw | kClsAsk;
        return dismiss(item, "not now");
#ifdef FD_IMAGE_NOTICE
    case K::ImageNotice:
        return is(item, "install") || is(item, "download") ? kClsFw | kClsAsk : dismiss(item, "close");
    case K::ImageGet:
        return is(item, "stop") ? kClsFw : dismiss(item, "close");
#endif
    case K::LineOut:
        return is(item, "keep playing") ? kClsVol | kClsAsk : dismiss(item, "pause");
    case K::ClearHistory:
    case K::ClearStats:
    case K::ClearQueue:
    case K::ClearFavs:
        return yes_no(item, kClsData);
    case K::BtLeave:
        return is(item, "disconnect") ? kClsBt | kClsAsk : dismiss(item, "cancel");
    case K::BtPlay:
        return is(item, "disconnect and play") ? kClsBt | kClsAsk : dismiss(item, "cancel");
#ifdef FD_BOARD_A105
    case K::Restore:
        if (is(item, "erase and restore"))
            return kClsFw | kClsData;
        return dismiss(item, "cancel");
#endif
    }
    return kClsUnclassed;
}

uint16_t DevTree::cls_pull(int item)
{
    if (item > PullDown::Cell && item < PullDown::kItems)
        item = PullDown::Cell;
    else if (item > PullDown::Place && item < PullDown::TabFunction)
        item = PullDown::Place;
    switch ((PullDown::Item)item) {
    case PullDown::Bluetooth:
        return kClsBt;
    case PullDown::Wifi:
        return kClsNet;
    case PullDown::Airplane:
        return kClsNet | kClsBt;
    case PullDown::Gain:
    case PullDown::Eq:
        return kClsVol;
    case PullDown::Sleep:
        return kClsPower;
    case PullDown::Favorite:
        return kClsData | kClsNet;
    case PullDown::LockVolume:
        return kClsLock;
    case PullDown::UsbDac:
        return kClsUsb;
    case PullDown::Crossfeed:
    case PullDown::Shuffle:
    case PullDown::Repeat:
    case PullDown::Search:
    case PullDown::Settings:
    case PullDown::Dimmer:
    case PullDown::Brighter:
    case PullDown::Brightness:
    case PullDown::Prev:
    case PullDown::Play:
    case PullDown::Next:
    case PullDown::Track:
    case PullDown::Place:
    case PullDown::TabFunction:
    case PullDown::TabIcon:
        return 0;
    case PullDown::Open:
        return kClsBt | kClsNet;
    case PullDown::Cell:
        return kClsData;
    case PullDown::kItems:
        return kClsUnclassed;
    }
    return kClsUnclassed;
}

uint16_t DevTree::cls_vol(int part)
{
    switch ((VolumeHud::Hit)part) {
    case VolumeHud::None:
    case VolumeHud::Plus:
    case VolumeHud::Minus:
        return kClsVol;
    case VolumeHud::Exit:
    case VolumeHud::Prev:
    case VolumeHud::Ring:
    case VolumeHud::Next:
    case VolumeHud::Find:
        return 0;
    }
    return kClsUnclassed;
}

uint16_t DevTree::cls_sheet(const char* verb)
{
    if (!verb)
        return kClsUnclassed;
    for (const VerbCls& v : kVerbs)
        if (!strcmp(verb, v.verb))
            return v.cls;
    for (const char* head : kVerbHeads)
        if (begins(verb, head))
            return 0;
    return kClsUnclassed;
}

uint16_t DevTree::cls_page(int page, int act)
{
    using E = EqPage::Act;
    using B = BtPage::Act;
    using U = UsbDacPage::Act;
    using W = WifiPage::Act;
    using L = LedPage::Act;
    using P = PairPage::Act;
    switch ((PageId)page) {
    case PageId::Eq:
        switch ((E)act) {
        case E::None:
        case E::Back:
            return 0;
        case E::Changed:
            return kClsVol | kClsData;
        case E::Band:
        case E::BandAdded:
        case E::Pick:
            return kClsVol;
        case E::Delete:
        case E::Rename:
        case E::Import:
        case E::Export:
        case E::Update:
        case E::Reset:
            return kClsData;
        }
        return kClsUnclassed;
    case PageId::Bt:
        switch ((B)act) {
        case B::Back:
        case B::None:
        case B::NowPlaying:
        case B::Played:
        case B::Radio:
        case B::Codec:
        case B::Bluetooth:
        case B::Hybrid:
            return kClsBt;
        case B::EqChanged:
            return kClsBt | kClsVol | kClsData;
        case B::EqBand:
        case B::EqBandAdded:
        case B::EqPick:
            return kClsBt | kClsVol;
        case B::EqDelete:
        case B::EqRename:
        case B::EqImport:
        case B::EqExport:
        case B::EqUpdate:
        case B::EqReset:
            return kClsBt | kClsData;
        }
        return kClsUnclassed;
    case PageId::UsbDac:
        switch ((U)act) {
        case U::None:
        case U::Back:
            return 0;
        case U::Feedback:
        case U::Output:
            return kClsUsb;
        case U::Gain:
            return kClsVol;
        case U::EqChanged:
            return kClsVol | kClsData;
        case U::EqBand:
        case U::EqBandAdded:
        case U::EqPick:
            return kClsVol;
        case U::EqDelete:
        case U::EqRename:
        case U::EqImport:
        case U::EqExport:
        case U::EqUpdate:
        case U::EqReset:
            return kClsData;
        }
        return kClsUnclassed;
    case PageId::Wifi:
        switch ((W)act) {
        case W::Back:
            return 0;
        case W::None:
        case W::Keyboard:
        case W::Security:
        case W::Sheet:
            return kClsNet;
        }
        return kClsUnclassed;
    case PageId::Stats:
        switch ((L)act) {
        case L::None:
        case L::Back:
            return 0;
        case L::Pick:
            return kClsData;
        }
        return kClsUnclassed;
    case PageId::Led:
        switch ((L)act) {
        case L::None:
        case L::Back:
        case L::Pick:
            return 0;
        }
        return kClsUnclassed;
    case PageId::Web:
    case PageId::Sync:
        switch ((L)act) {
        case L::None:
        case L::Back:
            return 0;
        case L::Pick:
            return kClsNet;
        }
        return kClsUnclassed;
    case PageId::FirstStart:
        switch ((L)act) {
        case L::None:
        case L::Back:
            return 0;
        case L::Pick:
            return kClsData;
        }
        return kClsUnclassed;
    case PageId::CompanionPair:
        switch ((P)act) {
        case P::Back:
        case P::None:
        case P::Open:
            return kClsBt;
        }
        return kClsUnclassed;
    case PageId::System:
        return kClsUsb;
    case PageId::Hub:
    case PageId::Artist:
    case PageId::Album:
    case PageId::Np:
    case PageId::Queue:
    case PageId::Settings:
    case PageId::Playlists:
    case PageId::Radio:
    case PageId::History:
    case PageId::List:
    case PageId::Search:
    case PageId::Stream:
    case PageId::Rescan:
    case PageId::Service:
    case PageId::SvcArtist:
    case PageId::SvcAlbum:
    case PageId::SvcLogin:
    case PageId::AlbumCol:
    case PageId::Apps:
    case PageId::Books:
    case PageId::Wb:
    case PageId::SearchHits:
    case PageId::Read:
        return 0;
    }
    return kClsUnclassed;
}

uint16_t DevTree::cls_kbd(int target)
{
    switch ((KbTarget)target) {
    case KbTarget::DevEcho:
    case KbTarget::Search:
    case KbTarget::LyricsOffset:
    case KbTarget::FindTitle:
    case KbTarget::FindArtist:
    case KbTarget::NothingText:
    case KbTarget::NothingSubtext:
        return 0;
    case KbTarget::WifiPassword:
    case KbTarget::WifiSsid:
    case KbTarget::SvcSearch:
    case KbTarget::SyncAddress:
    case KbTarget::StationAddress:
        return kClsNet;
    case KbTarget::EqRename:
    case KbTarget::PlRename:
    case KbTarget::MoveTo:
    case KbTarget::TagText:
    case KbTarget::StationName:
        return kClsData;
    case KbTarget::EqValue:
        return kClsVol;
    case KbTarget::ClockField:
        return kClsSys;
    case KbTarget::Balance:
        return cls_setting((int)SettingsPage::Key::Balance);
    case KbTarget::BtPin:
        return kClsBt;
    }
    return kClsUnclassed;
}

}

#pragma GCC diagnostic pop
