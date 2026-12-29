// coop/dev/b04_drill.cpp -- see coop/dev/b04_drill.h.

#include "coop/dev/b04_drill.h"

#include "coop/build_trust/build_trust.h"
#include "coop/cheats/cheat_policy.h"
#include "coop/cheats/cheat_request.h"
#include "coop/cheats/cheat_run.h"
#include "coop/cheats/item_catalog.h"
#include "coop/cheats/self_teleport.h"
#include "coop/commands/command_sync.h"
#include "coop/comms/chat_feed.h"
#include "coop/comms/chat_sync.h"
#include "coop/config/config.h"
#include "coop/config/config_registry.h"
#include "coop/dev/drill_chat.h"
#include "coop/dev/event_trigger.h"
#include "coop/interactables/sat_console_sync.h"
#include "coop/interactables/tv_link_sync.h"
#include "coop/items/save_record_wire.h"
#include "coop/moderation/ban_list.h"
#include "coop/net/blob_chunks.h"
#include "coop/net/build_share.h"
#include "coop/net/identity_key_policy.h"
#include "coop/net/peer_admission.h"
#include "coop/net/peer_identity.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/permissions/permission_host.h"
#include "coop/player/players_registry.h"
#include "coop/props/prop_save_data.h"
#include "coop/props/prop_snapshot.h"
#include "coop/save/join_window_baseline.h"
#include "coop/session/join_progress.h"
#include "coop/session/net_pump.h"
#include "coop/version.h"
#include "coop/world/area_travel_sync.h"
#include "coop/world/spill_sync.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/tv.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/spawn_menu.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/world/game_rules.h"
#include "ue_wrap/world/world_singleton.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace coop::dev::b04_drill {
namespace {

namespace AT = coop::area_travel_sync;
namespace BS = coop::net::build_share;
namespace CH = coop::cheats;
namespace DC = coop::dev::drill_chat;
namespace E  = ue_wrap::engine;
namespace N  = coop::net;
namespace PL = coop::players;
namespace R  = ue_wrap::reflection;
namespace TV = ue_wrap::tv;
namespace W  = coop::save_record_wire;
namespace WI = ue_wrap::world_identity;

int Mode() {
    static const int mode = []() {
        const std::string v = coop::config::ReadEnv("VOTVCOOP_B04_DRILL");
        if (v == "1") return 1;
        if (v == "2") return 2;
        if (v == "3") return 3;
        if (v == "4") return 4;
        if (v == "5") return 5;
        if (v == "6") return 6;
        return 0;
    }();
    return mode;
}

uint64_t NowMs() { return ::GetTickCount64(); }

bool HostSettled(coop::net::Session& s) {
    return WI::CurrentWorldKind() == WI::WorldKind::Gameplay &&
           ue_wrap::world_singleton::Gamemode() != nullptr &&
           !AT::HostTravelInFlight() &&
           s.IsSlotWorldReady(1) &&
           !coop::prop_snapshot::HasSnapshotFor(1) &&
           coop::prop_snapshot::IsBracketClosed(1) &&
           !coop::join_window_baseline::IsLateWindowOpen(1);
}

bool ClientSettled() {
    return coop::net_pump::IsWorldSettled() &&
           coop::join_progress::CurrentPhase() == coop::join_progress::Phase::Idle &&
           WI::CurrentWorldKind() == WI::WorldKind::Gameplay &&
           PL::Registry::Get().Local() != nullptr &&
           !AT::ClientTravelInFlight();
}

void HostFail(const char* why) {
    UE_LOGW("[B04] host DONE FAIL (mode=%d): %s", Mode(), why);
}

void ClientFail(const char* why) {
    UE_LOGW("[B04] client DONE FAIL (mode=%d): %s", Mode(), why);
}

bool IsHex32(const std::string& s) {
    if (s.size() != 32) return false;
    for (char c : s) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}

int CountCrowbars() {
    int n = 0;
    for (void* o : R::FindObjectsByClass(L"prop_crowbar_C")) {
        if (o && R::IsLive(o) && !R::NameStartsWith(R::NameOf(o), L"Default__")) ++n;
    }
    return n;
}

void Put16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v));
    b.push_back(static_cast<uint8_t>(v >> 8));
}

void Put32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

bool FeedContains(const char* needle) {
    bool found = false;
    coop::chat_feed::ForEachRow([&](const coop::chat_feed::RowView& r) {
        if (r.line.find(needle) != std::string_view::npos) found = true;
    });
    return found;
}

// ============================================================================
// Mode 2 (B04.3): local build_share off + identity key policy + distinct keys
// ============================================================================
bool g_m2hDone = false;
bool g_m2cDone = false;
uint64_t g_m2hAt = 0;
uint64_t g_m2cAt = 0;

void TickMode2(bool isHost, coop::net::Session& s) {
    const uint64_t now = NowMs();
    if (isHost) {
        if (g_m2hDone || !HostSettled(s)) { if (!g_m2hDone) g_m2hAt = 0; return; }
        if (g_m2hAt == 0) { g_m2hAt = now; return; }
        if (now - g_m2hAt < 2000) return;
        const bool shareOff = !coop::config::ResolveFlag(coop::config_registry::rows::net_share_build);
        const bool updatesOff = coop::config::ResolveEnum(coop::config_registry::rows::net_build_updates) == "off";
        const std::string localGuid = N::peer_identity::LocalGuid();
        const std::string guestGuid = s.ProvedGuidForSlot(1);
        const bool distinctKey = IsHex32(localGuid) && IsHex32(guestGuid) && localGuid != guestGuid;
        using N::identity_key_file::ChooseKeySource;
        using N::identity_key_file::KeyRead;
        using N::identity_key_file::KeySource;
        const bool policyOk =
            ChooseKeySource(true, KeyRead::Loaded, KeyRead::Loaded) == KeySource::UseAccount &&
            ChooseKeySource(true, KeyRead::Unreadable, KeyRead::Loaded) == KeySource::Temporary &&
            ChooseKeySource(true, KeyRead::Denied, KeyRead::Missing) == KeySource::Temporary;
        UE_LOGI("[B04-3] host shareOff=%d updatesOff=%d distinctKey=%d policyOk=%d",
                shareOff ? 1 : 0, updatesOff ? 1 : 0, distinctKey ? 1 : 0, policyOk ? 1 : 0);
        if (shareOff && updatesOff && distinctKey && policyOk) {
            UE_LOGI("[B04] host DONE PASS (mode=2)");
        } else {
            HostFail("build_share/identity policy check failed on host");
        }
        g_m2hDone = true;
    } else {
        if (g_m2cDone || !ClientSettled()) { if (!g_m2cDone) g_m2cAt = 0; return; }
        if (g_m2cAt == 0) { g_m2cAt = now; return; }
        if (now - g_m2cAt < 2000) return;
        const bool shareOff = !coop::config::ResolveFlag(coop::config_registry::rows::net_share_build);
        const bool updatesOff = coop::config::ResolveEnum(coop::config_registry::rows::net_build_updates) == "off";
        const bool provedHost = N::peer_admission::ClientProvedHost();
        // Build a synthetic MVUP kNotice frame with a non-matching sha256 and matching game target.
        std::vector<uint8_t> frame;
        Put32(frame, 0x5055564Du);  // "MVUP"
        frame.push_back(1);         // kNotice
        frame.insert(frame.end(), 3, 0);
        Put16(frame, N::kProtocolVersion + 1);
        for (size_t i = 0; i < coop::build_trust::kShaBytes; ++i) {
            frame.push_back(static_cast<uint8_t>(coop::build_trust::Self().sha256[i] ^ 0xFFu));
        }
        Put32(frame, 500000u);
        frame.push_back(0);  // official = 0
        const std::string target(coop::version::kGameTarget);
        frame.push_back(static_cast<uint8_t>(target.size()));
        frame.insert(frame.end(), target.begin(), target.end());
        BS::ClientOnFrame(0x1234u, frame.data(), static_cast<int>(frame.size()));
        const bool noticeRefused = (BS::Peek() == BS::State::Idle);
        BS::Decline();
        const bool declineIdle = (BS::Snapshot().state == BS::State::Idle);
        UE_LOGI("[B04-3] client shareOff=%d updatesOff=%d provedHost=%d noticeRefused=%d declineIdle=%d",
                shareOff ? 1 : 0, updatesOff ? 1 : 0, provedHost ? 1 : 0,
                noticeRefused ? 1 : 0, declineIdle ? 1 : 0);
        if (shareOff && updatesOff && provedHost && noticeRefused && declineIdle) {
            UE_LOGI("[B04] client DONE PASS (mode=2)");
        } else {
            ClientFail("build_share notice refusal check failed on client");
        }
        g_m2cDone = true;
    }
}

// ============================================================================
// Mode 3 (B04.4): TV remote links disabled by default, local playback works
// ============================================================================
enum class M3H { WaitReady, WaitTv, WaitClientDone, Done };
enum class M3C { WaitRemote, VerifyLocal, Done };
M3H      g_m3h = M3H::WaitReady;
M3C      g_m3c = M3C::WaitRemote;
uint64_t g_m3hAt = 0;
uint64_t g_m3hDoneAt = 0;
uint64_t g_m3cAt = 0;
uint64_t g_m3cSeenAt = 0;
bool     g_m3SpawnedTv = false;

void* EnsurePoweredTv() {
    ue_wrap::game_rules::ForceCustomContent(true);
    const std::vector<void*> all = TV::FindAll();
    if (all.empty()) return nullptr;
    for (void* tv : all) TV::ForcePowered(tv, true);
    return all.front();
}

void TickMode3(bool isHost, coop::net::Session& s) {
    const uint64_t now = NowMs();
    if (isHost) {
        switch (g_m3h) {
        case M3H::WaitReady: {
            if (!HostSettled(s)) { g_m3hAt = 0; return; }
            if (g_m3hAt == 0) { g_m3hAt = now; return; }
            if (now - g_m3hAt < 2000) return;
            const bool tvOff = !coop::config::ResolveFlag(coop::config_registry::rows::tv_links);
            const bool plyOff = !coop::config::ResolveFlag(coop::config_registry::rows::net_tv_links_players);
            if (!tvOff || !plyOff) { HostFail("tv_links not off"); g_m3h = M3H::Done; return; }
            if (!EnsurePoweredTv() && !g_m3SpawnedTv) {
                g_m3SpawnedTv = true;
                void* me = PL::Registry::Get().Local();
                void* cls = ue_wrap::asset_load::LoadObjectByPath(L"/Game/objects/prop_minitv.prop_minitv_C");
                ue_wrap::FVector at{};
                void* made = nullptr;
                if (me && cls && E::TryGetActorLocation(me, at)) {
                    const ue_wrap::FVector fwd = E::GetActorForwardVector(me);
                    made = E::SpawnActor(cls, {at.X + fwd.X * 150.f, at.Y + fwd.Y * 150.f, at.Z + 40.f});
                }
                UE_LOGI("[B04-4] host spawned prop_minitv_C: %d", made ? 1 : 0);
                if (!made) { HostFail("could not spawn prop_minitv_C"); g_m3h = M3H::Done; return; }
            }
            g_m3hAt = now;
            g_m3h = M3H::WaitTv;
            break;
        }
        case M3H::WaitTv: {
            void* tv = EnsurePoweredTv();
            const std::wstring key = tv ? ue_wrap::prop::GetInteractableKeyString(tv) : std::wstring();
            const bool ready = tv && !key.empty() && key != L"None";
            if (!ready || (g_m3SpawnedTv && now - g_m3hAt < 5000)) {
                if (now - g_m3hAt > 20000) { HostFail("spawned prop_minitv_C never got valid key"); g_m3h = M3H::Done; }
                return;
            }
            N::TvLinkPayload p{};
            N::WireKeyFromString(key, p.key);
            p.op = N::kTvOpPlay;
            const char* url = "http://127.0.0.1:1/b044_remote.mp4";
            p.linkLen = static_cast<uint16_t>(std::strlen(url));
            std::memcpy(p.link, url, p.linkLen);
            s.SendReliableToSlot(1, N::ReliableKind::TvLink, &p, sizeof(p));
            DC::Say("b044 remote-sent");
            g_m3hAt = now;
            g_m3h = M3H::WaitClientDone;
            break;
        }
        case M3H::WaitClientDone:
            if (DC::SeenHas("b044 client-done")) {
                if (g_m3hDoneAt == 0) { g_m3hDoneAt = now; return; }
                if (now - g_m3hDoneAt < 1500) return;
                const bool hostOpened0 = (coop::tv_link_sync::Opened() == 0);
                UE_LOGI("[B04-4] host tvLinksOff=1 hostOpened=%llu",
                        static_cast<unsigned long long>(coop::tv_link_sync::Opened()));
                if (hostOpened0) UE_LOGI("[B04] host DONE PASS (mode=3)");
                else HostFail("client local TV link leaked to host");
                g_m3h = M3H::Done;
            } else if (now - g_m3hAt > 35000) {
                HostFail("timed out waiting for b044 client-done");
                g_m3h = M3H::Done;
            }
            break;
        case M3H::Done:
            break;
        }
    } else {
        switch (g_m3c) {
        case M3C::WaitRemote:
            if (!ClientSettled()) return;
            if (!DC::SeenHas("b044 remote-sent")) return;
            if (g_m3cSeenAt == 0) { g_m3cSeenAt = now; return; }
            if (now - g_m3cSeenAt < 1500) return;
            g_m3cAt = now;
            g_m3c = M3C::VerifyLocal;
            break;
        case M3C::VerifyLocal: {
            void* tv = EnsurePoweredTv();
            if (!tv) {
                if (now - g_m3cAt < 10000) return;
                ClientFail("client never saw mirrored prop_minitv_C");
                g_m3c = M3C::Done;
                return;
            }
            const bool tvOff = !coop::config::ResolveFlag(coop::config_registry::rows::tv_links);
            const bool plyOff = !coop::config::ResolveFlag(coop::config_registry::rows::net_tv_links_players);
            const uint64_t remoteOpened = coop::tv_link_sync::Opened();
            const bool localOk = coop::tv_link_sync::PlayLocal(tv, L"http://127.0.0.1:1/b044_local.mp4");
            const uint64_t localOpened = coop::tv_link_sync::Opened();
            UE_LOGI("[B04-4] client tvLinksOff=%d remoteOpened=%llu localOk=%d localOpened=%llu",
                    (tvOff && plyOff) ? 1 : 0,
                    static_cast<unsigned long long>(remoteOpened),
                    localOk ? 1 : 0,
                    static_cast<unsigned long long>(localOpened));
            DC::Say("b044 client-done");
            if (tvOff && plyOff && remoteOpened == 0 && localOk && localOpened == 1) {
                UE_LOGI("[B04] client DONE PASS (mode=3)");
            } else {
                ClientFail("tv_links remote ignore or local play check failed");
            }
            g_m3c = M3C::Done;
            break;
        }
        case M3C::Done:
            break;
        }
    }
}

// ============================================================================
// Mode 4 (B04.5): F1 cheats policy, removed events, rate limit, teleport, menu
// ============================================================================
enum class M4H { WaitReady, WaitStep1, WaitCheatsOn, WaitStep2, Settle, Done };
enum class M4C { WaitStep1, WaitOffResult, WaitStep2, WaitRefused, WaitBurst, WaitUnstuck, Done };
M4H      g_m4h = M4H::WaitReady;
M4C      g_m4c = M4C::WaitStep1;
uint64_t g_m4hAt = 0;
uint64_t g_m4cAt = 0;
int      g_m4Crowbars0 = 0;
int      g_m4Crowbars1 = 0;
uint32_t g_m4Off0 = 0, g_m4Unk0 = 0, g_m4Ref0 = 0, g_m4Ok0 = 0, g_m4Rate0 = 0;
std::vector<N::CheatResultPayload> g_m4Res;

void OnB04CheatResult(const N::CheatResultPayload& p) { g_m4Res.push_back(p); }

void TickMode4(bool isHost, coop::net::Session& s) {
    using N::CheatReason;
    const uint64_t now = NowMs();
    if (isHost) {
        switch (g_m4h) {
        case M4H::WaitReady: {
            if (!HostSettled(s)) { g_m4hAt = 0; return; }
            CH::item_catalog::RequestRefresh();
            const auto names = CH::item_catalog::Names();
            if (!names || names->size() <= 100) return;
            if (g_m4hAt == 0) { g_m4hAt = now; return; }
            if (now - g_m4hAt < 2000) return;
            bool removedAbsent = true;
            for (const auto& ev : coop::dev::event_trigger::Events()) {
                if (std::strcmp(ev.name, "flowerSpawner") == 0 ||
                    std::strcmp(ev.name, "trySpawnInsomniac") == 0 ||
                    std::strcmp(ev.name, "paperGray") == 0) {
                    removedAbsent = false;
                }
            }
            const bool playerEvOk = !CH::EventOpenToPlayers("obelisk") &&
                                    !CH::EventOpenToPlayers("badsun") &&
                                    CH::EventOpenToPlayers("arirGraff_3");
            if (!removedAbsent || !playerEvOk || CH::PlayersMayCheat()) {
                HostFail("removed events present, event gate wrong, or cheats start ON");
                g_m4h = M4H::Done;
                return;
            }
            g_m4Crowbars0 = CountCrowbars();
            g_m4Off0 = CH::AnsweredFor(1, CheatReason::Off);
            DC::Say("b045 step1-off");
            g_m4hAt = now;
            g_m4h = M4H::WaitStep1;
            break;
        }
        case M4H::WaitStep1:
            if (DC::SeenHas("b045 step1-ok")) {
                coop::command_sync::Submit("set net.allow_player_cheats 1");
                g_m4hAt = now;
                g_m4h = M4H::WaitCheatsOn;
            } else if (now - g_m4hAt > 30000) {
                HostFail("timed out waiting for b045 step1-ok");
                g_m4h = M4H::Done;
            }
            break;
        case M4H::WaitCheatsOn:
            if (CH::PlayersMayCheat()) {
                g_m4Crowbars1 = CountCrowbars();
                g_m4Unk0 = CH::AnsweredFor(1, CheatReason::UnknownEvent);
                g_m4Ref0 = CH::AnsweredFor(1, CheatReason::Refused);
                g_m4Ok0 = CH::AnsweredFor(1, CheatReason::Ok);
                g_m4Rate0 = CH::AnsweredFor(1, CheatReason::Rate);
                DC::Say("b045 step2-on");
                g_m4hAt = now;
                g_m4h = M4H::WaitStep2;
            } else if (now - g_m4hAt > 15000) {
                HostFail("set net.allow_player_cheats 1 did not apply");
                g_m4h = M4H::Done;
            }
            break;
        case M4H::WaitStep2:
            if (DC::SeenHas("b045 step2-done")) {
                g_m4hAt = now;
                g_m4h = M4H::Settle;
            } else if (now - g_m4hAt > 40000) {
                HostFail("timed out waiting for b045 step2-done");
                g_m4h = M4H::Done;
            }
            break;
        case M4H::Settle: {
            if (now - g_m4hAt < 1500) return;
            const int cbDelta = CountCrowbars() - g_m4Crowbars1;
            const uint32_t offD = CH::AnsweredFor(1, CheatReason::Off) - g_m4Off0;
            const uint32_t unkD = CH::AnsweredFor(1, CheatReason::UnknownEvent) - g_m4Unk0;
            const uint32_t refD = CH::AnsweredFor(1, CheatReason::Refused) - g_m4Ref0;
            const uint32_t okD = CH::AnsweredFor(1, CheatReason::Ok) - g_m4Ok0;
            const uint32_t rateD = CH::AnsweredFor(1, CheatReason::Rate) - g_m4Rate0;
            coop::command_sync::Submit("reset net.allow_player_cheats");
            UE_LOGI("[B04-5] host removedAbsent=1 crowbarsDelta=%d off=%u unk=%u refused=%u ok=%u rate=%u",
                    cbDelta, offD, unkD, refD, okD, rateD);
            if (cbDelta == 10 && offD >= 1 && unkD >= 1 && refD >= 2 && okD >= 2 && rateD >= 1) {
                UE_LOGI("[B04] host DONE PASS (mode=4)");
            } else {
                HostFail("host cheat policy/count verification failed");
            }
            g_m4h = M4H::Done;
            break;
        }
        case M4H::Done:
            break;
        }
    } else {
        switch (g_m4c) {
        case M4C::WaitStep1:
            if (!ClientSettled() || !DC::SeenHas("b045 step1-off")) return;
            g_m4Res.clear();
            CH::SetResultObserver(&OnB04CheatResult);
            CH::SpawnItem("crowbar", 1, N::kCheatInFront);
            g_m4cAt = now;
            g_m4c = M4C::WaitOffResult;
            break;
        case M4C::WaitOffResult:
            if (g_m4Res.size() >= 1) {
                if (static_cast<CheatReason>(g_m4Res[0].reason) != CheatReason::Off) {
                    CH::SetResultObserver(nullptr);
                    ClientFail("expected Off when net.allow_player_cheats is false");
                    g_m4c = M4C::Done;
                    return;
                }
                DC::Say("b045 step1-ok");
                g_m4cAt = now;
                g_m4c = M4C::WaitStep2;
            } else if (now - g_m4cAt > 15000) {
                CH::SetResultObserver(nullptr);
                ClientFail("timed out waiting for Off CheatResult");
                g_m4c = M4C::Done;
            }
            break;
        case M4C::WaitStep2:
            if (!DC::SeenHas("b045 step2-on") || !CH::PlayersMayCheat()) {
                if (now - g_m4cAt > 25000) {
                    CH::SetResultObserver(nullptr);
                    ClientFail("timed out waiting for cheats enabled");
                    g_m4c = M4C::Done;
                }
                return;
            }
            g_m4Res.clear();
            CH::FireEvent("flowerSpawner");
            CH::FireEvent("obelisk");
            CH::SpawnItem("c4", 1, N::kCheatInFront);
            g_m4cAt = now;
            g_m4c = M4C::WaitRefused;
            break;
        case M4C::WaitRefused:
            if (g_m4Res.size() >= 3) {
                // Wait 1.5s so the burst-10 bucket refills completely (3 tokens/sec) before the 5+5+1 burst.
                if (now - g_m4cAt < 1800) return;
                CH::SpawnItem("crowbar", 5, N::kCheatInFront);
                CH::SpawnItem("crowbar", 5, N::kCheatInFront);
                CH::SpawnItem("crowbar", 1, N::kCheatInFront);
                g_m4cAt = now;
                g_m4c = M4C::WaitBurst;
            } else if (now - g_m4cAt > 15000) {
                CH::SetResultObserver(nullptr);
                ClientFail("timed out waiting for 3 refused CheatResults");
                g_m4c = M4C::Done;
            }
            break;
        case M4C::WaitBurst:
            if (g_m4Res.size() >= 6) {
                CH::self_teleport::Unstuck();
                g_m4cAt = now;
                g_m4c = M4C::WaitUnstuck;
            } else if (now - g_m4cAt > 20000) {
                CH::SetResultObserver(nullptr);
                ClientFail("timed out waiting for burst CheatResults");
                g_m4c = M4C::Done;
            }
            break;
        case M4C::WaitUnstuck: {
            if (now - g_m4cAt < 600) return;
            CH::SetResultObserver(nullptr);
            int flowerUnk = 0, storyRef = 0, c4Ref = 0, burstOk = 0, rateLim = 0;
            for (const auto& r : g_m4Res) {
                const auto why = static_cast<CheatReason>(r.reason);
                if (why == CheatReason::UnknownEvent) ++flowerUnk;
                else if (why == CheatReason::Refused && r.op == static_cast<uint8_t>(N::CheatOp::Event)) ++storyRef;
                else if (why == CheatReason::Refused && r.op == static_cast<uint8_t>(N::CheatOp::SpawnItem)) ++c4Ref;
                else if (why == CheatReason::Ok && r.done == 5) ++burstOk;
                else if (why == CheatReason::Rate) ++rateLim;
            }
            void* me = PL::Registry::Get().Local();
            ue_wrap::FVector loc{};
            bool unstuckOk = false;
            if (me && E::TryGetActorLocation(me, loc)) {
                float pitch = 0.f;
                if (void* ctrl = E::GetController(me)) pitch = E::GetControlRotation(ctrl).Pitch;
                if (pitch > 180.f) pitch -= 360.f;
                unstuckOk = std::isfinite(loc.X) && std::isfinite(loc.Y) && std::isfinite(loc.Z) &&
                            pitch >= -89.5f && pitch <= 89.5f;
            }
            (void)ue_wrap::spawn_menu::Open(me);
            ue_wrap::spawn_menu::OnWorldChange(me);
            const bool menuReleased = !ue_wrap::spawn_menu::IsOpen();
            DC::Say("b045 step2-done");
            UE_LOGI("[B04-5] client off=1 flowerUnknown=%d storyRefused=%d c4Refused=%d burstOk=%d rateLimited=%d unstuckOk=%d menuReleased=%d",
                    flowerUnk, storyRef, c4Ref, burstOk, rateLim, unstuckOk ? 1 : 0, menuReleased ? 1 : 0);
            if (flowerUnk == 1 && storyRef == 1 && c4Ref == 1 && burstOk == 2 && rateLim == 1 &&
                unstuckOk && menuReleased) {
                UE_LOGI("[B04] client DONE PASS (mode=4)");
            } else {
                ClientFail("mode 4 client cheat/teleport/menu checks failed");
            }
            g_m4c = M4C::Done;
            break;
        }
        case M4C::Done:
            break;
        }
    }
}

// ============================================================================
// Mode 5 (B04.6): permissions, /set guard, sat_console block, ban write fail, mute
// ============================================================================
enum class M5H { WaitClientSent, WaitMuted, WaitBlockedCheck, Done };
enum class M5C { WaitReady, WaitReplies, WaitTestMuted, WaitHostDone, Done };
M5H      g_m5h = M5H::WaitClientSent;
M5C      g_m5c = M5C::WaitReady;
uint64_t g_m5hAt = 0;
uint64_t g_m5cAt = 0;
int      g_m5Replies = 0;
bool     g_m5PermProtected = false;
bool     g_m5BanWriteWarn = false;
bool     g_m5SetBlocked = false;
bool     g_m5SatBlocked = false;
std::string g_m5GuestGuid;

void OnB04Reply(std::string_view) { ++g_m5Replies; }

std::vector<uint8_t> BuildSatLineBlob(const std::wstring& line) {
    std::vector<uint8_t> b;
    W::AppU8(b, 0);        // kOpLine
    W::AppI32(b, -1);      // kNoDish (ROOT)
    W::AppWStr(b, L"ROOT");
    W::AppWStr(b, L"");
    W::AppWStr(b, line);
    return b;
}

void TickMode5(bool isHost, coop::net::Session& s) {
    const uint64_t now = NowMs();
    if (isHost) {
        switch (g_m5h) {
        case M5H::WaitClientSent: {
            if (!HostSettled(s) || !DC::SeenHas("b046 client-sent")) return;
            g_m5SetBlocked = !coop::config::ResolveFlag(coop::config_registry::rows::net_allow_player_cheats) &&
                             !coop::config::ResolveFlag(coop::config_registry::rows::net_allow_other_builds);
            g_m5SatBlocked = (coop::sat_console_sync::LaneCounts().linesRun == 0);
            namespace PH = coop::permissions::host;
            coop::permissions::HolderKey hostKey{coop::permissions::HolderKind::User, N::peer_identity::LocalGuid()};
            coop::permissions::Action act{};
            act.sourceId = "b046";
            act.description = "b046 non-owner edit host";
            const auto res = PH::Apply(hostKey, [](coop::permissions::Model&, std::string*) { return true; },
                                       /*callerIsOwner=*/false, {"multivoid.chat"}, act);
            g_m5PermProtected = (res.outcome == PH::ApplyOutcome::Refused);
            const bool banSelf = coop::ban_list::RunSelftest();
            coop::ban_list::Load(L"");  // memory-only -> writes fail explicitly
            bool addPersisted = true, remPersisted = true;
            const char* kFakeId = "0123456789abcdef0123456789abcdef";
            const bool added = coop::ban_list::Add(kFakeId, "b046", "", "test", &addPersisted);
            const bool failFlag = coop::ban_list::LastWriteFailed();
            const bool removed = coop::ban_list::Remove(kFakeId, &remPersisted);
            g_m5BanWriteWarn = banSelf && added && !addPersisted && failFlag && removed && !remPersisted;
            g_m5GuestGuid = s.ProvedGuidForSlot(1);
            coop::command_sync::Submit("mv user " + g_m5GuestGuid + " permission set multivoid.chat false");
            coop::command_sync::Submit("mv user " + g_m5GuestGuid + " permission set multivoid.voice false");
            g_m5hAt = now;
            g_m5h = M5H::WaitMuted;
            break;
        }
        case M5H::WaitMuted: {
            const bool chatOff = !coop::permissions::host::Allows(g_m5GuestGuid, "multivoid.chat", true, false);
            const bool voiceOff = s.IsSlotVoiceMuted(1);
            if (chatOff && voiceOff) {
                DC::Say("b046 test-muted");
                g_m5hAt = now;
                g_m5h = M5H::WaitBlockedCheck;
            } else if (now - g_m5hAt > 15000) {
                HostFail("revoking multivoid.chat/voice did not take effect");
                g_m5h = M5H::Done;
            }
            break;
        }
        case M5H::WaitBlockedCheck: {
            if (now - g_m5hAt < 2500) return;
            const bool chatBlocked = !FeedContains("b046_should_be_blocked");
            const bool voiceMuted = s.IsSlotVoiceMuted(1);
            coop::command_sync::Submit("mv user " + g_m5GuestGuid + " permission unset multivoid.chat");
            coop::command_sync::Submit("mv user " + g_m5GuestGuid + " permission unset multivoid.voice");
            DC::Say("b046 host-done");
            UE_LOGI("[B04-6] host setBlocked=%d satBlocked=%d hostPermProtected=%d banWriteWarn=%d chatBlocked=%d voiceMuted=%d",
                    g_m5SetBlocked ? 1 : 0, g_m5SatBlocked ? 1 : 0, g_m5PermProtected ? 1 : 0,
                    g_m5BanWriteWarn ? 1 : 0, chatBlocked ? 1 : 0, voiceMuted ? 1 : 0);
            if (g_m5SetBlocked && g_m5SatBlocked && g_m5PermProtected && g_m5BanWriteWarn &&
                chatBlocked && voiceMuted) {
                UE_LOGI("[B04] host DONE PASS (mode=5)");
            } else {
                HostFail("mode 5 host permission/moderation verification failed");
            }
            g_m5h = M5H::Done;
            break;
        }
        case M5H::Done:
            break;
        }
    } else {
        switch (g_m5c) {
        case M5C::WaitReady: {
            if (!ClientSettled()) { g_m5cAt = 0; return; }
            if (g_m5cAt == 0) { g_m5cAt = now; return; }
            if (now - g_m5cAt < 2000) return;
            g_m5Replies = 0;
            coop::command_sync::SetReplyObserver(&OnB04Reply);
            coop::command_sync::Submit("set net.allow_player_cheats 1");
            coop::command_sync::Submit("set net.allow_other_builds 1");
            const auto b1 = BuildSatLineBlob(L"del.wg");
            const auto b2 = BuildSatLineBlob(L"respawn_sack");
            coop::blob_chunks::SendBlobToSlot(&s, 0, N::ReliableKind::SatConsole, 7001u, b1);
            coop::blob_chunks::SendBlobToSlot(&s, 0, N::ReliableKind::SatConsole, 7002u, b2);
            g_m5cAt = now;
            g_m5c = M5C::WaitReplies;
            break;
        }
        case M5C::WaitReplies:
            if (now - g_m5cAt < 2500) return;
            DC::Say("b046 client-sent");
            g_m5cAt = now;
            g_m5c = M5C::WaitTestMuted;
            break;
        case M5C::WaitTestMuted: {
            if (!DC::SeenHas("b046 test-muted")) {
                if (now - g_m5cAt > 30000) {
                    coop::command_sync::SetReplyObserver(nullptr);
                    ClientFail("timed out waiting for b046 test-muted");
                    g_m5c = M5C::Done;
                }
                return;
            }
            coop::chat_sync::QueueSend("b046_should_be_blocked");
            N::VoiceStatePayload vp{};
            vp.micMuted = 0;
            vp.voiceDisabled = 0;
            s.SendReliableToSlot(0, N::ReliableKind::VoiceState, &vp, sizeof(vp));
            g_m5cAt = now;
            g_m5c = M5C::WaitHostDone;
            break;
        }
        case M5C::WaitHostDone:
            if (DC::SeenHas("b046 host-done")) {
                coop::command_sync::SetReplyObserver(nullptr);
                const bool cheatsOff = !CH::PlayersMayCheat();
                UE_LOGI("[B04-6] client replies=%d cheatsOff=%d satSent=2",
                        g_m5Replies, cheatsOff ? 1 : 0);
                if (g_m5Replies >= 2 && cheatsOff) {
                    UE_LOGI("[B04] client DONE PASS (mode=5)");
                } else {
                    ClientFail("mode 5 client reply/cheatsOff check failed");
                }
                g_m5c = M5C::Done;
            } else if (now - g_m5cAt > 25000) {
                coop::command_sync::SetReplyObserver(nullptr);
                ClientFail("timed out waiting for b046 host-done");
                g_m5c = M5C::Done;
            }
            break;
        case M5C::Done:
            break;
        }
    }
}

// ============================================================================
// Mode 6 (B04.7): spill allowlist/bounds/queue, spoofed save, foreign data, flood
// ============================================================================
enum class M6H { WaitReady, WaitFloodDone, Settle, Done };
enum class M6C { WaitReady, WaitHostDone, Done };
M6H      g_m6h = M6H::WaitReady;
M6C      g_m6c = M6C::WaitReady;
uint64_t g_m6hAt = 0;
uint64_t g_m6cAt = 0;
uint32_t g_m6Ref0 = 0;
uint32_t g_m6Made0 = 0;

void SendSpill(coop::net::Session& s, const wchar_t* cls, const ue_wrap::FVector& loc, float sc, float proc) {
    N::SpillPayload p{};
    N::WireKeyFromString(cls, p.cls);
    p.loc[0] = loc.X; p.loc[1] = loc.Y; p.loc[2] = loc.Z;
    p.scale[0] = sc; p.scale[1] = sc; p.scale[2] = sc;
    p.process = proc;
    p.splash = 0;
    p.origin = 1;
    s.SendReliableToSlot(0, N::ReliableKind::SpillIntent, &p, sizeof(p));
}

std::string NarrowAscii(const std::wstring& w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t c : w) if (c >= 32 && c < 127) s.push_back(static_cast<char>(c));
    return s;
}

void TickMode6(bool isHost, coop::net::Session& s) {
    const uint64_t now = NowMs();
    if (isHost) {
        switch (g_m6h) {
        case M6H::WaitReady: {
            if (!HostSettled(s)) { g_m6hAt = 0; return; }
            if (g_m6hAt == 0) { g_m6hAt = now; return; }
            if (now - g_m6hAt < 2000) return;
            g_m6Ref0 = coop::spill_sync::RefusedCount();
            g_m6Made0 = coop::spill_sync::MadeCount();
            std::wstring key = L"b047_host_key";
            void* propCls = R::FindClass(L"prop_C");
            if (propCls) {
                for (void* o : R::FindObjectsByClass(L"prop_drive_C")) {
                    if (!o || !R::IsLive(o) || R::NameStartsWith(R::NameOf(o), L"Default__")) continue;
                    if (!coop::prop_save_data::Covers(o)) continue;
                    const std::wstring k = ue_wrap::prop::GetInteractableKeyString(o);
                    if (!k.empty() && k != L"None" && k.size() <= 31) {
                        key = k;
                        coop::prop_save_data::ExpectRecordFor(o, key, /*senderSlot=*/0);
                        break;
                    }
                }
            }
            DC::Say("b047 ready " + NarrowAscii(key));
            g_m6hAt = now;
            g_m6h = M6H::WaitFloodDone;
            break;
        }
        case M6H::WaitFloodDone:
            if (DC::SeenHas("b047 flood-done")) {
                g_m6hAt = now;
                g_m6h = M6H::Settle;
            } else if (now - g_m6hAt > 30000) {
                HostFail("timed out waiting for b047 flood-done");
                g_m6h = M6H::Done;
            }
            break;
        case M6H::Settle: {
            if (now - g_m6hAt < 1500) return;
            const uint32_t refDelta = coop::spill_sync::RefusedCount() - g_m6Ref0;
            const uint32_t madeDelta = coop::spill_sync::MadeCount() - g_m6Made0;
            const bool survived = s.running() && s.connected();
            DC::Say("b047 host-done");
            UE_LOGI("[B04-7] host spillRefused=%u spillMade=%u floodSurvived=%d",
                    refDelta, madeDelta, survived ? 1 : 0);
            if (refDelta >= 4 && madeDelta <= 8 && survived) {
                UE_LOGI("[B04] host DONE PASS (mode=6)");
            } else {
                HostFail("mode 6 host spill/flood validation failed");
            }
            g_m6h = M6H::Done;
            break;
        }
        case M6H::Done:
            break;
        }
    } else {
        switch (g_m6c) {
        case M6C::WaitReady: {
            std::string keyAscii;
            if (!ClientSettled() || !DC::SeenRestOf("b047 ready ", &keyAscii)) return;
            ue_wrap::FVector loc{};
            if (void* me = PL::Registry::Get().Local()) E::TryGetActorLocation(me, loc);
            // 1. Four invalid SpillIntent payloads.
            SendSpill(s, L"prop_c4_C", loc, 1.f, 0.f);
            SendSpill(s, L"grime_arirGraffiti_C", loc, 1.f, 0.f);
            SendSpill(s, L"grime_blood_C", loc, 10.f, 0.f);
            SendSpill(s, L"grime_blood_C", loc, 1.f, 500.f);
            // 2. Burst of 12 valid SpillIntent payloads (bucket/pending cap <= 8).
            for (int i = 0; i < 12; ++i) {
                SendSpill(s, L"grime_blood_C", {loc.X + static_cast<float>(i), loc.Y, loc.Z}, 1.f, 0.f);
            }
            // 3. Spoofed SaveTransferBegin & SaveTransferChunk toward host.
            N::SaveTransferBeginPayload stb{};
            stb.totalBytes = 1024;
            stb.chunkCount = 1;
            s.SendReliableToSlot(0, N::ReliableKind::SaveTransferBegin, &stb, sizeof(stb));
            uint8_t dummyChunk[20] = {};
            s.SendReliableToSlot(0, N::ReliableKind::SaveTransferChunk, dummyChunk, sizeof(dummyChunk));
            // 4. Foreign PropSaveDataIntent for the host's awaited key.
            std::vector<uint8_t> body;
            body.push_back(2);  // kBodyVersion
            body.push_back(static_cast<uint8_t>(keyAscii.size()));
            body.insert(body.end(), keyAscii.begin(), keyAscii.end());
            W::AppU32(body, 4u);
            body.insert(body.end(), {1, 2, 3, 4});
            coop::blob_chunks::SendBlobToSlot(&s, 0, N::ReliableKind::PropSaveDataIntent, 8999u, body);
            // 5. Flood of 20 partial 2-chunk PropSaveDataIntent frames (dropped past cap 4).
            for (uint32_t seq = 9001u; seq <= 9020u; ++seq) {
                N::BlobChunkPayload cp{};
                cp.blobSeq = seq;
                cp.chunkIdx = 0;
                cp.chunks = 2;
                cp.chunkLen = 16;
                std::memset(cp.data, 0x42, 16);
                s.SendReliableToSlot(0, N::ReliableKind::PropSaveDataIntent, &cp, sizeof(cp));
            }
            DC::Say("b047 flood-done");
            g_m6cAt = now;
            g_m6c = M6C::WaitHostDone;
            break;
        }
        case M6C::WaitHostDone:
            if (DC::SeenHas("b047 host-done")) {
                UE_LOGI("[B04-7] client sentBadSpills=4 sentBurstSpills=12 sentSpoofSave=2 sentForeignData=1 sentFlood=20");
                UE_LOGI("[B04] client DONE PASS (mode=6)");
                g_m6c = M6C::Done;
            } else if (now - g_m6cAt > 25000) {
                ClientFail("timed out waiting for b047 host-done");
                g_m6c = M6C::Done;
            }
            break;
        case M6C::Done:
            break;
        }
    }
}

}  // namespace

void Tick(coop::net::Session& session) {
    const int m = Mode();
    if (m <= 1 || !session.running()) return;
    const bool isHost = (session.role() == N::Role::Host);
    // Arm drill_chat history before any peer can transmit a coordination line (B03.5 lesson).
    (void)DC::SeenHas("__b04_arm");
    switch (m) {
    case 2: TickMode2(isHost, session); break;
    case 3: TickMode3(isHost, session); break;
    case 4: TickMode4(isHost, session); break;
    case 5: TickMode5(isHost, session); break;
    case 6: TickMode6(isHost, session); break;
    default: break;
    }
}

void OnDisconnect() {
    if (Mode() == 0) return;
    CH::SetResultObserver(nullptr);
    coop::command_sync::SetReplyObserver(nullptr);
    g_m2hDone = g_m2cDone = false;
    g_m2hAt = g_m2cAt = 0;
    g_m3h = M3H::WaitReady;
    g_m3c = M3C::WaitRemote;
    g_m3hAt = g_m3hDoneAt = g_m3cAt = g_m3cSeenAt = 0;
    g_m3SpawnedTv = false;
    g_m4h = M4H::WaitReady;
    g_m4c = M4C::WaitStep1;
    g_m4hAt = g_m4cAt = 0;
    g_m4Res.clear();
    g_m5h = M5H::WaitClientSent;
    g_m5c = M5C::WaitReady;
    g_m5hAt = g_m5cAt = 0;
    g_m5Replies = 0;
    g_m6h = M6H::WaitReady;
    g_m6c = M6C::WaitReady;
    g_m6hAt = g_m6cAt = 0;
}

}  // namespace coop::dev::b04_drill
