// coop/dev/b14_drill.cpp -- Live verification drills for Block B14 (voice, UI, media).
// Controlled via env VOTVCOOP_B14_DRILL in {solo, media, voice_ui}.

#include "coop/dev/b14_drill.h"

#include "coop/comms/chat_feed.h"
#include "coop/comms/chat_sync.h"
#include "coop/config/config.h"
#include "coop/config/config_registry.h"
#include "coop/interactables/tv_link_sync.h"
#include "coop/net/session.h"
#include "coop/player/item_activate.h"
#include "coop/player/nameplate.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/prop_sound.h"
#include "coop/session/net_pump.h"
#include "coop/session/player_handshake.h"
#include "coop/voice/voice_chat.h"
#include "ui/imgui_overlay.h"
#include "ui/multiplayer_menu.h"

#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/desk/desk_audio.h"
#include "ue_wrap/devices/tv.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/world/game_rules.h"
#include "ue_wrap/world/world_singleton.h"

#include <windows.h>

#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace coop::dev::b14_drill {
namespace {

namespace E  = ue_wrap::engine;
namespace OI = ue_wrap::object_index;
namespace R  = ue_wrap::reflection;
namespace TV = ue_wrap::tv;
using Clock = std::chrono::steady_clock;
using ue_wrap::FLinearColor;
using ue_wrap::FVector;

constexpr const wchar_t* kColorNames[5] = {
    L"color_panelBase",
    L"color_panelLow",
    L"color_panelMid",
    L"color_panelHigh",
    L"color_panelConsole",
};

std::string Setting() {
    static int s_init = 0;
    static std::string s_mode;
    if (!s_init) {
        s_init = 1;
        char buf[32]{};
        if (const auto len = ::GetEnvironmentVariableA("VOTVCOOP_B14_DRILL", buf, sizeof(buf));
            len > 0 && len < sizeof(buf))
            s_mode = buf;
    }
    return s_mode;
}

bool g_done = false;
int g_step = 0;
Clock::time_point g_next{};
Clock::time_point g_deadline{};
FLinearColor g_savedColors[5]{};
bool g_haveSavedColors = false;
void* g_tv1 = nullptr;
void* g_tv2 = nullptr;
int32_t g_tv1Ch = -1;
int32_t g_tv2Ch = -1;
int g_skinLinesBefore = 0;
int g_skinLinesOff = 0;
int g_skinLinesOn = 0;

bool IsZero(const FLinearColor& c) {
    return c.R == 0.f && c.G == 0.f && c.B == 0.f && c.A == 0.f;
}

bool IsDarkUser(const FLinearColor& c) {
    return c.R == 0.f && c.G == 0.f && c.B == 0.f && std::fabs(c.A - 1.f) < 0.001f;
}

void* ActiveSettings() {
    void* gm = ue_wrap::world_singleton::Gamemode();
    if (!gm || !R::IsLive(gm)) return nullptr;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(gm), L"activeSettingsFile");
    if (off < 0) return nullptr;
    void* s = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(gm) + off);
    return (s && R::IsLive(s)) ? s : nullptr;
}

bool ReadColor(void* settings, int i, FLinearColor& out) {
    if (!settings || !R::IsLive(settings)) return false;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(settings), kColorNames[i]);
    if (off < 0) return false;
    std::memcpy(&out, static_cast<const uint8_t*>(settings) + off, sizeof(out));
    return true;
}

bool WriteColor(void* settings, int i, const FLinearColor& c) {
    if (!settings || !R::IsLive(settings)) return false;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(settings), kColorNames[i]);
    if (off < 0) return false;
    std::memcpy(static_cast<uint8_t*>(settings) + off, &c, sizeof(c));
    return true;
}

void SaveColors(void* settings) {
    if (g_haveSavedColors) return;
    for (int i = 0; i < 5; ++i) ReadColor(settings, i, g_savedColors[i]);
    g_haveSavedColors = true;
}

void RestoreColors(void* settings) {
    if (!g_haveSavedColors || !settings) return;
    for (int i = 0; i < 5; ++i) WriteColor(settings, i, g_savedColors[i]);
}

void* SpawnTvNear(void* local, const wchar_t* preferredClass, const FVector& offset) {
    void* cls = OI::ClassByName(preferredClass);
    if (!cls) cls = ue_wrap::asset_load::LoadObjectByPath(L"/Game/objects/prop_minitv.prop_minitv_C");
    if (!cls) cls = OI::ClassByName(L"prop_minitv_C");
    if (!cls) return nullptr;
    FVector loc{};
    if (!E::TryGetActorLocation(local, loc)) return nullptr;
    loc.X += offset.X;
    loc.Y += offset.Y;
    loc.Z += offset.Z;
    return E::SpawnActor(cls, loc);
}

void EnsureCustomContentOn() {
    if (void* gi = ue_wrap::world_singleton::GameInstance(); gi && R::IsLive(gi)) {
        const int32_t metaOff = R::FindPropertyOffset(R::ClassOf(gi), L"metadataObject");
        if (metaOff >= 0) {
            void* meta = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(gi) + metaOff);
            if (meta && R::IsLive(meta))
                ue_wrap::game_rules::WriteSavedRule(meta, "customContent", "1");
        }
    }
    if (ue_wrap::game_rules::ReadCustomContent() == 1) return;
    const bool ok = ue_wrap::game_rules::ForceCustomContent(true);
    UE_LOGI("[B14] ForceCustomContent(true) ok=%d now=%d",
            ok ? 1 : 0, ue_wrap::game_rules::ReadCustomContent());
}

int CountSkinFeedLines() {
    int count = 0;
    coop::chat_feed::ForEachRow([&](const coop::chat_feed::RowView& r) {
        if (r.line.find("changed skin to") != std::string_view::npos) ++count;
    });
    return count;
}

// ---- SOLO DRILL (B14.2 Q-05, B14.3, B14.5 Q-02) ----
void StepSolo() {
    if (g_done) return;
    const auto now = Clock::now();
    if (now < g_next) return;

    void* local = coop::players::Registry::Get().Local();
    if (!local) {
        g_next = now + std::chrono::milliseconds(500);
        return;
    }
    void* settings = ActiveSettings();
    if (!settings) {
        g_next = now + std::chrono::milliseconds(500);
        return;
    }

    if (g_step == 0) {
        // Wait 3s after local player + settings exist so initial startup LoadGame/setSettings settles.
        if (g_deadline.time_since_epoch().count() == 0) {
            g_deadline = now + std::chrono::seconds(3);
            g_next = now + std::chrono::milliseconds(500);
            return;
        }
        if (now < g_deadline) {
            g_next = now + std::chrono::milliseconds(300);
            return;
        }
        SaveColors(settings);
        const bool imguiOk = ui::imgui_overlay::ImguiReady();
        const int plasmaLoaded = OI::ClassByName(L"prop_tvPlasma_C") ? 1 : 0;
        const int miniLoaded   = OI::ClassByName(L"prop_minitv_C") ? 1 : 0;
        const int tv2Loaded    = OI::ClassByName(L"prop_tv2_C") ? 1 : 0;
        UE_LOGI("[B14-SOLO] uiReady=%d settings=%p classes tv2=%d minitv=%d plasma=%d",
                imguiOk ? 1 : 0, settings, tv2Loaded, miniLoaded, plasmaLoaded);
        // Phase 1: corrupt ALL 5 panel colors to (0,0,0,0)
        const FLinearColor zero{0.f, 0.f, 0.f, 0.f};
        for (int i = 0; i < 5; ++i) WriteColor(settings, i, zero);
        g_step = 1;
        g_deadline = now + std::chrono::seconds(4);
        g_next = now + std::chrono::milliseconds(900);
        return;
    }

    if (g_step == 1) {
        bool allRestored = true;
        for (int i = 0; i < 5; ++i) {
            FLinearColor c{};
            if (!ReadColor(settings, i, c) || IsZero(c)) { allRestored = false; break; }
        }
        if (!allRestored && now < g_deadline) {
            g_next = now + std::chrono::milliseconds(300);
            return;
        }
        UE_LOGI("[B14-SOLO] repairedAll=%d settings=%p", allRestored ? 1 : 0, settings);
        // Phase 2: user dark (0,0,0,1) on Base + ONLY Console corrupted to (0,0,0,0)
        WriteColor(settings, 0, FLinearColor{0.f, 0.f, 0.f, 1.f});
        WriteColor(settings, 4, FLinearColor{0.f, 0.f, 0.f, 0.f});
        g_step = 2;
        g_deadline = now + std::chrono::seconds(4);
        g_next = now + std::chrono::milliseconds(900);
        return;
    }

    if (g_step == 2) {
        FLinearColor c0{}, c4{};
        ReadColor(settings, 0, c0);
        ReadColor(settings, 4, c4);
        if (IsZero(c4) && now < g_deadline) {
            g_next = now + std::chrono::milliseconds(300);
            return;
        }
        const bool repairedPartial = !IsZero(c4);
        const bool darkPreserved = IsDarkUser(c0);
        UE_LOGI("[B14-SOLO] repairedPartial=%d darkPreserved=%d settings=%p baseRGBA=%.2f,%.2f,%.2f,%.2f consoleRGB=%.2f,%.2f,%.2f",
                repairedPartial ? 1 : 0, darkPreserved ? 1 : 0, settings,
                c0.R, c0.G, c0.B, c0.A, c4.R, c4.G, c4.B);
        RestoreColors(settings);

        // Phase 3: TV solo smoke (Q-05 Plasma TV if loaded, else minitv)
        EnsureCustomContentOn();
        void* tv = SpawnTvNear(local, L"prop_tvPlasma_C", FVector{180.f, 0.f, 40.f});
        int openedOk = 0;
        if (tv) {
            TV::ForcePowered(tv, true);
            const bool chOk = TV::TakeAnyChannel(tv);
            const bool urlOk = TV::OpenLink(tv, L"http://127.0.0.1:1/b14_test.mp4", L"http://127.0.0.1:1/b14_test.mp4");
            const bool missingOk = TV::OpenLink(tv, L"__missing_local_file__.mp4", L"__missing_local_file__.mp4");
            openedOk = (chOk && urlOk) ? 1 : 0;
            UE_LOGI("[B14-SOLO] tv cls='%ls' ch=%d chOk=%d urlOk=%d missingOk=%d",
                    R::ClassNameOf(tv).c_str(), TV::ChannelOf(tv), chOk ? 1 : 0, urlOk ? 1 : 0, missingOk ? 1 : 0);
        } else {
            UE_LOGW("[B14-SOLO] could not spawn TV");
        }
        const bool pass = ui::imgui_overlay::ImguiReady() && repairedPartial && darkPreserved && openedOk;
        UE_LOGI("[B14-SOLO] DONE %s uiReady=%d repairedPartial=%d darkPreserved=%d tvOk=%d",
                pass ? "PASS" : "FAIL",
                ui::imgui_overlay::ImguiReady() ? 1 : 0,
                repairedPartial ? 1 : 0,
                darkPreserved ? 1 : 0,
                openedOk);
        g_done = true;
    }
}

// ---- MEDIA DRILL (B14.2: 2 TVs, channel isolation RAW-682, remote controls, rejoin) ----
void StepMedia(net::Session& session) {
    if (g_done || !session.connected()) return;
    const auto now = Clock::now();
    if (now < g_next) return;
    const bool host = session.role() == net::Role::Host;
    void* local = coop::players::Registry::Get().Local();
    if (!local) { g_next = now + std::chrono::milliseconds(500); return; }

    if (g_step == 0) {
        EnsureCustomContentOn();
        if (!host) {
            // Wait up to 25 s for both links + at least 1 control from host.
            if (g_deadline.time_since_epoch().count() == 0)
                g_deadline = now + std::chrono::seconds(45);
            const uint64_t opened = coop::tv_link_sync::Opened();
            const uint64_t ctrls  = coop::tv_link_sync::Controls();
            if ((opened < 2 || ctrls < 1) && now < g_deadline) {
                g_next = now + std::chrono::milliseconds(500);
                return;
            }
            const bool pass = opened >= 2 && ctrls >= 1;
            UE_LOGI("[B14-MEDIA] role=CLIENT DONE %s opened=%llu controls=%llu tvCount=%zu",
                    pass ? "PASS" : "FAIL",
                    static_cast<unsigned long long>(opened),
                    static_cast<unsigned long long>(ctrls),
                    TV::FindAll().size());
            g_done = true;
            return;
        }
        // HOST waits until client is world-ready.
        if (!session.IsSlotWorldReady(1)) {
            g_next = now + std::chrono::milliseconds(500);
            return;
        }
        EnsureCustomContentOn();
        g_tv1 = SpawnTvNear(local, L"prop_minitv_C", FVector{160.f, -80.f, 40.f});
        g_tv2 = SpawnTvNear(local, L"prop_tvPlasma_C", FVector{160.f, 80.f, 40.f});
        if (!g_tv1 || !g_tv2) {
            UE_LOGE("[B14-MEDIA] role=HOST DONE FAIL spawn tv1=%p tv2=%p", g_tv1, g_tv2);
            g_done = true;
            return;
        }
        TV::ForcePowered(g_tv1, true);
        TV::ForcePowered(g_tv2, true);
        g_step = 1;
        g_next = now + std::chrono::seconds(3);
        return;
    }

    if (g_step == 1) {
        const bool ch1Ok = TV::TakeAnyChannel(g_tv1);
        g_tv1Ch = TV::ChannelOf(g_tv1);
        const bool play1 = coop::tv_link_sync::PlayLocal(g_tv1, L"http://127.0.0.1:1/b14_tv1.mp4");
        UE_LOGI("[B14-MEDIA] role=HOST tv1 cls='%ls' ch1=%d ch1Ok=%d play1=%d",
                R::ClassNameOf(g_tv1).c_str(), g_tv1Ch, ch1Ok ? 1 : 0, play1 ? 1 : 0);
        g_step = 2;
        g_next = now + std::chrono::seconds(3);
        return;
    }

    if (g_step == 2) {
        const bool ch2Ok = TV::TakeAnyChannel(g_tv2);
        g_tv2Ch = TV::ChannelOf(g_tv2);
        const bool tv1Alive = TV::PlayerOf(g_tv1) != nullptr;
        const bool play2 = coop::tv_link_sync::PlayLocal(g_tv2, L"http://127.0.0.1:1/b14_tv2.mp4");
        UE_LOGI("[B14-MEDIA] role=HOST tv2 cls='%ls' ch2=%d ch2Ok=%d play2=%d tv1PlayerStillAlive=%d distinct=%d",
                R::ClassNameOf(g_tv2).c_str(), g_tv2Ch, ch2Ok ? 1 : 0, play2 ? 1 : 0,
                tv1Alive ? 1 : 0, (g_tv1Ch >= 0 && g_tv2Ch >= 0 && g_tv1Ch != g_tv2Ch) ? 1 : 0);
        g_step = 3;
        g_next = now + std::chrono::seconds(2);
        return;
    }

    if (g_step == 3) {
        const bool ctrlOk = coop::tv_link_sync::ControlLocal(g_tv1, net::kTvOpPause, 1.5);
        const bool pass = (g_tv1Ch >= 0 && g_tv2Ch >= 0 && g_tv1Ch != g_tv2Ch && TV::PlayerOf(g_tv1) != nullptr && ctrlOk);
        UE_LOGI("[B14-MEDIA] role=HOST DONE %s ch1=%d ch2=%d ctrlOk=%d",
                pass ? "PASS" : "FAIL", g_tv1Ch, g_tv2Ch, ctrlOk ? 1 : 0);
        g_done = true;
    }
}

// ---- VOICE + UI + INPUT DRILL (B14.1, B14.3, B14.4, B14.5, B14.7) ----
void StepVoiceUi(net::Session& session) {
    if (g_done || !session.connected()) return;
    const auto now = Clock::now();
    if (now < g_next) return;
    const bool host = session.role() == net::Role::Host;
    auto& reg = coop::players::Registry::Get();
    void* local = reg.Local();
    if (!local) { g_next = now + std::chrono::milliseconds(500); return; }

    if (g_step == 0) {
        const int other = host ? 1 : 0;
        if (host && !session.IsSlotWorldReady(1)) {
            g_next = now + std::chrono::milliseconds(500);
            return;
        }
        if (!reg.Puppet(static_cast<uint8_t>(other))) {
            g_next = now + std::chrono::milliseconds(500);
            return;
        }
        // Let voice_chat::Tick() update the listener pose from (0,0,0) first.
        if (g_deadline.time_since_epoch().count() == 0) {
            g_deadline = now + std::chrono::seconds(2);
            g_next = now + std::chrono::milliseconds(500);
            return;
        }
        if (now < g_deadline) {
            g_next = now + std::chrono::milliseconds(300);
            return;
        }
        // Check desk_audio offsets (RAW-403)
        int resolved = 0;
        int32_t denyOff = -1;
        bool att = false;
        const bool deskOk = ue_wrap::desk_audio::DebugVerifyOffsets(resolved, denyOff, att);
        UE_LOGI("[B14-VOICE] role=%s deskAudio ok=%d resolved=%d denyOff=%d attenuated=%d",
                host ? "HOST" : "CLIENT", deskOk ? 1 : 0, resolved, denyOff, att ? 1 : 0);

        // Check voice spatialization on live playback (RAW-070)
        bool pv = false;
        float gL = -1.f, gR = -1.f;
        coop::voice_chat::DebugForceSpeakerPos(other, 0.f, 0.f, 0.f, false);
        coop::voice_chat::DebugGetSlotAudio(other, pv, gL, gR);
        const bool noBodySilent = (!pv && gL == 0.f && gR == 0.f);
        FVector myPos{};
        E::TryGetActorLocation(local, myPos);
        coop::voice_chat::DebugForceSpeakerPos(other, myPos.X + 100.f, myPos.Y, myPos.Z, true);
        coop::voice_chat::DebugGetSlotAudio(other, pv, gL, gR);
        const bool nearAudible = (pv && gL > 0.5f && gR > 0.5f);
        const float nearL = gL, nearR = gR;
        coop::voice_chat::DebugForceSpeakerPos(other, myPos.X + 9000.f, myPos.Y, myPos.Z, true);
        coop::voice_chat::DebugGetSlotAudio(other, pv, gL, gR);
        const bool farSilent = (pv && gL == 0.f && gR == 0.f);
        UE_LOGI("[B14-VOICE] role=%s noBodySilent=%d nearAudible=%d (%.2f,%.2f) farSilent=%d",
                host ? "HOST" : "CLIENT", noBodySilent ? 1 : 0, nearAudible ? 1 : 0, nearL, nearR, farSilent ? 1 : 0);

        // Check nameplate viewport size (RAW-064 / Q-03)
        coop::nameplate::Snapshot ns;
        coop::nameplate::GetSnapshot(ns);
        UE_LOGI("[B14-UI] role=%s nameplate count=%d vp=%.0fx%.0f",
                host ? "HOST" : "CLIENT", ns.count, ns.viewportW, ns.viewportH);

        // B14.4: CLIENT runs rapid chat send (RAW-676) & live nickname rename (RAW-620).
        // Note: do NOT call item_activate::DebugForceToggle on the game thread (it blocks on GT::Post).
        if (!host) {
            for (int i = 1; i <= 5; ++i) {
                coop::chat_sync::QueueSend("b14_burst_" + std::to_string(i));
            }
            coop::player_handshake::AnnounceLocalNickname(session, L"B14Renamed");
        } else {
            // HOST tests skin change chat-line toggle (RAW-400)
            g_skinLinesBefore = CountSkinFeedLines();
            coop::config::SetValue(coop::config_registry::rows::ui_chat_skin_changes, "0");
            uint8_t payloadOff[16]{};
            payloadOff[0] = 1;
            const char* skin1 = "kel";
            payloadOff[1] = static_cast<uint8_t>(std::strlen(skin1));
            std::memcpy(payloadOff + 2, skin1, std::strlen(skin1));
            net::Session::ReliableMessage m1{};
            m1.kind = net::ReliableKind::SkinChange;
            m1.senderPeerSlot = 1;
            m1.payloadLen = static_cast<uint16_t>(2 + std::strlen(skin1));
            std::memcpy(m1.payload, payloadOff, static_cast<size_t>(m1.payloadLen));
            coop::player_handshake::HandleSkinChange(session, m1);
            g_skinLinesOff = CountSkinFeedLines() - g_skinLinesBefore;

            coop::config::SetValue(coop::config_registry::rows::ui_chat_skin_changes, "1");
            const char* skin2 = "kerfur_maid";
            payloadOff[1] = static_cast<uint8_t>(std::strlen(skin2));
            std::memcpy(payloadOff + 2, skin2, std::strlen(skin2));
            m1.payloadLen = static_cast<uint16_t>(2 + std::strlen(skin2));
            std::memcpy(m1.payload, payloadOff, static_cast<size_t>(m1.payloadLen));
            coop::player_handshake::HandleSkinChange(session, m1);
            g_skinLinesOn = CountSkinFeedLines() - g_skinLinesBefore;
            UE_LOGI("[B14-UI] role=HOST skinLinesOff=%d skinLinesOn=%d", g_skinLinesOff, g_skinLinesOn);
        }
        g_step = 1;
        g_deadline = now + std::chrono::seconds(14);
        g_next = now + std::chrono::seconds(2);
        return;
    }

    if (g_step == 1) {
        if (now < g_deadline) {
            if (host && coop::player_handshake::NicknameForSlot(1) == L"B14Renamed") {
                // Wait a moment so all held chat bursts drain too.
                g_step = 2;
                g_next = now + std::chrono::seconds(5);
                return;
            }
            if (!host && coop::player_handshake::LocalNickname() == L"B14Renamed") {
                g_step = 2;
                g_next = now + std::chrono::seconds(5);
                return;
            }
            g_next = now + std::chrono::milliseconds(500);
            return;
        }
        g_step = 2;
        return;
    }

    if (g_step == 2) {
        const std::wstring renamed = host
            ? coop::player_handshake::NicknameForSlot(1)
            : coop::player_handshake::LocalNickname();
        const bool nickOk = (renamed == L"B14Renamed");
        UE_LOGI("[B14-VOICE-UI] role=%s DONE %s renamed='%ls' nickOk=%d remote2d=%llu",
                host ? "HOST" : "CLIENT",
                nickOk ? "PASS" : "FAIL",
                renamed.c_str(),
                nickOk ? 1 : 0,
                static_cast<unsigned long long>(coop::prop_sound::RemoteDevice2DSpatializedCount()));
        g_done = true;
    }
}

}  // namespace

void TickSolo() {
    if (Setting() == "solo") StepSolo();
}

void Tick(net::Session& session) {
    const std::string mode = Setting();
    if (mode.empty()) return;
    if (mode == "media") StepMedia(session);
    else if (mode == "voice_ui") StepVoiceUi(session);
}

void OnDisconnect() {
    g_done = false;
    g_step = 0;
    g_next = {};
    g_deadline = {};
    g_haveSavedColors = false;
    g_tv1 = nullptr;
    g_tv2 = nullptr;
    g_tv1Ch = -1;
    g_tv2Ch = -1;
    g_skinLinesBefore = 0;
    g_skinLinesOff = 0;
    g_skinLinesOn = 0;
}

}  // namespace coop::dev::b14_drill
