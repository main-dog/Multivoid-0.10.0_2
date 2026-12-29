// coop/dev/b09_drill.cpp -- Live pair verification drills for Block B09 (b09_a, b09_b, b09_c).
// Controlled via env VOTVCOOP_B09_DRILL=b09_a|b09_b|b09_c.
#include "coop/dev/b09_drill.h"

#include "coop/interactables/desk_input_sync.h"
#include "coop/interactables/device_occupancy.h"
#include "coop/interactables/sat_console_sync.h"
#include "coop/interactables/sat_console_table.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/world/event_active_sync.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/desk/console_desk.h"
#include "ue_wrap/desk/desk_panels.h"
#include "ue_wrap/desk/radar_mods.h"
#include "ue_wrap/desk/sat_console.h"
#include "ue_wrap/devices/laptop.h"
#include "ue_wrap/devices/lightswitch.h"
#include "ue_wrap/devices/microwave.h"
#include "ue_wrap/devices/oven_screen.h"
#include "ue_wrap/devices/security_camera.h"
#include "ue_wrap/devices/serverbox.h"
#include "ue_wrap/world/active_events.h"

#include <windows.h>
#include <chrono>
#include <string>
#include <vector>

namespace coop::dev::b09_drill {
namespace {

namespace R  = ue_wrap::reflection;
namespace SB = ue_wrap::serverbox;
namespace CD = ue_wrap::console_desk;
namespace RM = ue_wrap::radar_mods;
namespace AE = ue_wrap::active_events;
using Clock = std::chrono::steady_clock;

std::string Mode() {
    static int s_init = 0;
    static std::string s_mode;
    if (!s_init) {
        s_init = 1;
        char buf[32]{};
        if (::GetEnvironmentVariableA("VOTVCOOP_B09_DRILL", buf, sizeof(buf)) > 0)
            s_mode = buf;
    }
    return s_mode;
}

bool g_done = false;
int g_step = 0;
Clock::time_point g_next{};

void StepA(net::Session& s, bool host) {
    auto& reg = players::Registry::Get();
    void* local = reg.Local();
    if (!local) return;
    if (host && g_step == 0) {
        if (reg.LifeOf(1) != players::PuppetLife::Alive) return;
        auto* p1 = reg.Puppet(1);
        if (!p1 || !p1->valid()) return;
        g_step = 1;
        g_next = Clock::now() + std::chrono::seconds(2);
    }
    if (!host && g_step == 0) {
        g_step = 1;
        g_next = Clock::now() + std::chrono::seconds(12);
        return;
    }
    if (Clock::now() < g_next) return;

    if (g_step == 1) {
        // B09.1: verify ping-hold clear API + activeEvents reconciler + SAT classification.
        coop::desk_input_sync::ClearPingHoldForSlot(1);
        const uint8_t pas = coop::desk_input_sync::PingActiveSlot();
        int32_t pruned = 0, clamped = 0;
        const bool aeOk = AE::EnsureResolved() && AE::PruneDeadSenders(pruned, clamped);
        const auto unkCls = coop::sat_console_table::Classify(L"not_a_real_cmd");
        const auto hlpCls = coop::sat_console_table::Classify(L"help");
        UE_LOGI("B09-A B09.1 role=%s pingActiveAfterClear=%u aeOk=%d unkHost=%d helpLocal=%d",
                host ? "HOST" : "CLIENT", static_cast<unsigned>(pas), aeOk ? 1 : 0,
                unkCls == coop::sat_console_table::Runs::OnHost ? 1 : 0,
                hlpCls == coop::sat_console_table::Runs::Here ? 1 : 0);

        // B09.2: verify DeviceKey / DeviceKeyHash resolves server boxes.
        std::vector<void*> servers;
        const size_t n = SB::ReadServers(servers);
        size_t keyed = 0;
        size_t roundtripOk = 0;
        for (void* sb : servers) {
            const uint64_t kh = SB::DeviceKeyHash(sb);
            if (kh != 0) {
                ++keyed;
                if (SB::FindByDeviceKeyHash(kh) == sb) ++roundtripOk;
            }
        }
        UE_LOGI("B09-A B09.2 role=%s servers=%zu keyed=%zu roundtrip=%zu",
                host ? "HOST" : "CLIENT", n, keyed, roundtripOk);

        // B09.3: verify cap label repaint, radar mods resolve, poster_c enum, ConsoleAlert send.
        const bool capOk = CD::EnsureResolved() && CD::RepaintCompMaxLevelLabel();
        const bool radOk = RM::EnsureResolved();
        void* pcls = ue_wrap::object_index::ClassByName(L"poster_c");
        if (!pcls) pcls = ue_wrap::object_index::ClassByName(L"poster_C");
        int posters = 0;
        if (pcls) {
            ue_wrap::object_index::ForEachInstance(pcls, [](void* raw, void* o, int32_t) {
                if (o && R::IsLive(o)) ++(*static_cast<int*>(raw));
            }, &posters);
        }
        UE_LOGI("B09-A B09.3 role=%s capRepaint=%d radarMods=%d posters=%d",
                host ? "HOST" : "CLIENT", capOk ? 1 : 0, radOk ? 1 : 0, posters);

        if (host) {
            net::ConsoleAlertPayload alert{};
            alert.ringAlarm = 0;
            const char msg[] = "B09-A probe alert";
            alert.len = static_cast<uint8_t>(sizeof(msg) - 1);
            std::memcpy(alert.text, msg, alert.len);
            s.SendReliable(net::ReliableKind::ConsoleAlert, &alert, sizeof(alert));
            UE_LOGI("B09-A ALERT_SENT");
        }
        g_step = 2;
        g_next = Clock::now() + std::chrono::seconds(4);
        return;
    }

    if (g_step == 2) {
        UE_LOGI("B09-A DONE role=%s", host ? "HOST" : "CLIENT");
        g_done = true;
    }
}

}  // namespace

void StepB(net::Session& s, bool host) {
    (void)s;
    auto& reg = players::Registry::Get();
    if (!reg.Local()) return;
    if (host && g_step == 0) {
        if (reg.LifeOf(1) != players::PuppetLife::Alive) return;
        auto* p1 = reg.Puppet(1);
        if (!p1 || !p1->valid()) return;
        g_step = 1;
        g_next = Clock::now() + std::chrono::seconds(2);
    }
    if (!host && g_step == 0) {
        g_step = 1;
        g_next = Clock::now() + std::chrono::seconds(12);
        return;
    }
    if (Clock::now() < g_next) return;

    if (g_step == 1) {
        // B09.4: verify laptop_C 5 pcpart_* ChildActorComponents (incl. pcpart_speakerr).
        void* lap = ue_wrap::laptop::EnsureResolved() ? ue_wrap::laptop::Instance() : nullptr;
        int partsOk = 0;
        if (lap) {
            const wchar_t* names[5] = {L"pcpart_block", L"pcpart_keyboard", L"pcpart_mouse", L"pcpart_speakerr", L"pcpart_zip"};
            for (const wchar_t* nm : names) {
                if (R::FindPropertyOffset(R::ClassOf(lap), nm) >= 0) ++partsOk;
            }
        }
        UE_LOGI("B09-B B09.4 role=%s laptopParts=%d/5", host ? "HOST" : "CLIENT", partsOk);

        // B09.5: verify power device classes resolve / enumerate cleanly.
        int bc = 0, cc = 0, pg = 0;
        if (void* c = ue_wrap::object_index::ClassByName(L"prop_batteryCharger_C"))
            ue_wrap::object_index::ForEachInstance(c, [](void* r, void* o, int32_t){ if (o && R::IsLive(o)) ++(*static_cast<int*>(r)); }, &bc);
        if (void* c = ue_wrap::object_index::ClassByName(L"prop_carBatteryCharger_C"))
            ue_wrap::object_index::ForEachInstance(c, [](void* r, void* o, int32_t){ if (o && R::IsLive(o)) ++(*static_cast<int*>(r)); }, &cc);
        if (void* c = ue_wrap::object_index::ClassByName(L"prop_generatorP_C"))
            ue_wrap::object_index::ForEachInstance(c, [](void* r, void* o, int32_t){ if (o && R::IsLive(o)) ++(*static_cast<int*>(r)); }, &pg);
        UE_LOGI("B09-B B09.5 role=%s battCharger=%d carCharger=%d portableGen=%d", host ? "HOST" : "CLIENT", bc, cc, pg);

        // B09.6: verify oven_screen::FindOvens (ForEachInstance) + microwave enum.
        const auto ovens = ue_wrap::oven_screen::FindOvens();
        int mws = 0;
        ue_wrap::microwave::ForEachMicrowave([&](void*) { ++mws; });
        UE_LOGI("B09-B B09.6 role=%s ovens=%zu microwaves=%d", host ? "HOST" : "CLIENT", ovens.size(), mws);

        g_step = 2;
        g_next = Clock::now() + std::chrono::seconds(2);
        return;
    }
    if (g_step == 2) {
        UE_LOGI("B09-B DONE role=%s", host ? "HOST" : "CLIENT");
        g_done = true;
    }
}

void StepC(net::Session& s, bool host) {
    (void)s;
    auto& reg = players::Registry::Get();
    if (!reg.Local()) return;
    if (host && g_step == 0) {
        if (reg.LifeOf(1) != players::PuppetLife::Alive) return;
        auto* p1 = reg.Puppet(1);
        if (!p1 || !p1->valid()) return;
        g_step = 1;
        g_next = Clock::now() + std::chrono::seconds(2);
    }
    if (!host && g_step == 0) {
        g_step = 1;
        g_next = Clock::now() + std::chrono::seconds(12);
        return;
    }
    if (Clock::now() < g_next) return;

    if (g_step == 1) {
        // B09.7: verify desk panels resolve/read + generator_C count.
        ue_wrap::desk_panels::Masks dm{};
        const bool panelsOk = ue_wrap::desk_panels::EnsureResolved() && ue_wrap::desk_panels::Read(dm);
        int gens = 0;
        if (void* c = ue_wrap::object_index::ClassByName(L"generator_C"))
            ue_wrap::object_index::ForEachInstance(c, [](void* r, void* o, int32_t){ if (o && R::IsLive(o)) ++(*static_cast<int*>(r)); }, &gens);
        UE_LOGI("B09-C B09.7 role=%s panelsOk=%d maskOn=%u maskUns=%u gens=%d",
                host ? "HOST" : "CLIENT", panelsOk ? 1 : 0,
                static_cast<unsigned>(dm.on), static_cast<unsigned>(dm.unscrewed), gens);

        // B09.8: verify lightswitch Q-08 CachedObjRef resolve + security_camera resolve.
        const bool lsOk = ue_wrap::lightswitch::EnsureResolved() && ue_wrap::lightswitch::EnsureSwitchResolved();
        const bool camOk = ue_wrap::security_camera::EnsureResolved();
        const bool wall1 = ue_wrap::object_index::ClassByName(L"prop_lightIntWall1_C") != nullptr;
        UE_LOGI("B09-C B09.8 role=%s lsOk=%d camOk=%d wall1=%d",
                host ? "HOST" : "CLIENT", lsOk ? 1 : 0, camOk ? 1 : 0, wall1 ? 1 : 0);

        // B09.9: verify cremator_C / woodchipper_C / prop_gascan_C resolve/enum.
        int crem = 0, chip = 0;
        if (void* c = ue_wrap::object_index::ClassByName(L"cremator_C"))
            ue_wrap::object_index::ForEachInstance(c, [](void* r, void* o, int32_t){ if (o && R::IsLive(o)) ++(*static_cast<int*>(r)); }, &crem);
        if (void* c = ue_wrap::object_index::ClassByName(L"woodchipper_C"))
            ue_wrap::object_index::ForEachInstance(c, [](void* r, void* o, int32_t){ if (o && R::IsLive(o)) ++(*static_cast<int*>(r)); }, &chip);
        UE_LOGI("B09-C B09.9 role=%s cremator=%d woodchipper=%d", host ? "HOST" : "CLIENT", crem, chip);

        g_step = 2;
        g_next = Clock::now() + std::chrono::seconds(2);
        return;
    }
    if (g_step == 2) {
        UE_LOGI("B09-C DONE role=%s", host ? "HOST" : "CLIENT");
        g_done = true;
    }
}

void Tick(net::Session& session) {
    if (g_done || !session.connected()) return;
    const std::string mode = Mode();
    if (mode.empty()) return;
    const bool host = (session.role() == net::Role::Host);
    if (mode == "b09_a") {
        StepA(session, host);
    } else if (mode == "b09_b") {
        StepB(session, host);
    } else if (mode == "b09_c") {
        StepC(session, host);
    }
}

}  // namespace coop::dev::b09_drill
