// coop/dev/b11_drill.cpp -- Live pair verification drill for Block B11 (b11_a).
// Controlled via env VOTVCOOP_B11_DRILL=b11_a.
#include "coop/dev/b11_drill.h"

#include "coop/creatures/creature_hit.h"
#include "coop/creatures/npc_mirror_brain.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"

#include "ue_wrap/actors/wisp.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"

#include "coop/dev/drill_chat.h"
#include "coop/dev/director/director.h"
#include "coop/dev/set_clock.h"
#include "coop/dev/spawn_npc.h"
#include "coop/element/mirror_managers.h"
#include "coop/element/registry.h"
#include "coop/creatures/hunt_target.h"
#include "coop/net/net_clock.h"
#include "coop/player/player_hit.h"
#include "coop/player/player_damage.h"
#include "coop/props/prop_snapshot.h"
#include "coop/session/net_pump.h"
#include "coop/session/join_progress.h"
#include "harness/screenshot.h"
#include "ue_wrap/actors/vitals.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/component_calls.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/save_capture.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/core/fname_utils.h"
#include "coop/player/hand_item_mirror.h"
#include "ue_wrap/actors/inventory_item.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/engine/engine_attach.h"
#include "coop/creatures/walker_state_client.h"
#include "coop/creatures/walker_target.h"
#include "coop/creatures/walker_gaze_host.h"
#include "ue_wrap/actors/ambient_creature.h"
#include "coop/world/area_travel_sync.h"
#include "coop/dev/erie_drill.h"
#include "ue_wrap/actors/prop.h"
#include "../world/poolwalker_pose.h"
#include <cmath>
#include <algorithm>
#include <windows.h>
#include <chrono>
#include <string>

namespace coop::dev::b11_drill {
namespace {

namespace R  = ue_wrap::reflection;
namespace OI = ue_wrap::object_index;
using Clock = std::chrono::steady_clock;

unsigned suiteIndex=0;
std::string Setting() {
    static int s_init = 0;
    static std::string s_mode;
    if (!s_init) {
        s_init = 1;
        char buf[32]{};
        if (const auto len = ::GetEnvironmentVariableA("VOTVCOOP_B11_DRILL", buf, sizeof(buf)); len && len < sizeof(buf))
            s_mode = buf;
    }
    return s_mode;
}

constexpr const char* rounds[]={"hands","quest","ambient"};
constexpr const char* nightRounds[]={"gaze","night","stab"};
constexpr const char* fieldRounds[]={"hands","day","ambient"};
constexpr const char* replayRounds[]={"jip","hands","gamer"};
bool Suite(){return Setting()=="replay" || Setting()=="suite" || Setting()=="evening" || Setting()=="field";}
size_t RoundCount(){
    if(Setting()=="field")return std::size(fieldRounds);
    if(Setting()=="replay")return std::size(replayRounds);
    return Setting()=="suite"?std::size(rounds):std::size(nightRounds);
}
std::string Mode(){
    auto value=Setting();
    if(value=="replay" && suiteIndex<std::size(replayRounds))return replayRounds[suiteIndex];
    if(value=="field" && suiteIndex<std::size(fieldRounds))return fieldRounds[suiteIndex];
    if(value=="suite" && suiteIndex<std::size(rounds))return rounds[suiteIndex];
    if(value=="evening" && suiteIndex<std::size(nightRounds))return nightRounds[suiteIndex];
    return value;
}
bool g_done = false;
int g_step = 0;
Clock::time_point g_next{};

void StepA(net::Session& s, bool host) {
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
        const char* role = host ? "HOST" : "CLIENT";
        // B11.1: object_index seeded and DrainAll operational.
        const bool drainOk = OI::IsSeeded() && (OI::DrainAll() != SIZE_MAX);
        UE_LOGI("B11-A B11.1 role=%s drainOk=%d", role, drainOk ? 1 : 0);

        // B11.2: npc_mirror_brain names resolved + Tick() safe + class check.
        const bool brainNamesOk = coop::npc_mirror_brain::ResolveClassNames();
        coop::npc_mirror_brain::Tick();
        const bool krampusCls = OI::ClassByName(L"npc_krampus_C") != nullptr;
        const bool insomCls = OI::ClassByName(L"insomniac_C") != nullptr;
        UE_LOGI("B11-A B11.2 role=%s brainNamesOk=%d krampusCls=%d insomCls=%d",
                role, brainNamesOk ? 1 : 0, krampusCls ? 1 : 0, insomCls ? 1 : 0);

        // B11.3: Erie plush classes check.
        const bool eriePlush = OI::ClassByName(L"prop_eriePlush_C") != nullptr;
        const bool erieHold = OI::ClassByName(L"prop_erieHold_C") != nullptr;
        UE_LOGI("B11-A B11.3 role=%s eriePlush=%d erieHold=%d", role, eriePlush ? 1 : 0, erieHold ? 1 : 0);

        // B11.4: Kerfur base classes resolve cleanly.
        const bool kNpc = OI::ClassByName(L"kerfurOmega_C") != nullptr;
        const bool kProp = OI::ClassByName(L"prop_kerfurOmega_C") != nullptr;
        UE_LOGI("B11-A B11.4 role=%s kerfurOk=%d kNpc=%d kProp=%d",
                role, (kNpc && kProp) ? 1 : 0, kNpc ? 1 : 0, kProp ? 1 : 0);

        // B11.5: kerfusPossessor_C class presence check.
        const bool possCls = OI::ClassByName(L"kerfusPossessor_C") != nullptr;
        UE_LOGI("B11-A B11.5 role=%s possCls=%d", role, possCls ? 1 : 0);

        // B11.6: creature_hit null-safe + hunt/laser classes probe.
        const bool hitSafe = !coop::creature_hit::IsDelivered(nullptr);
        const bool arirCls = OI::ClassByName(L"npc_arirFollower_C") != nullptr;
        const bool lazerCls = OI::ClassByName(L"doohickeyLazer_C") != nullptr;
        UE_LOGI("B11-A B11.6 role=%s hitSafe=%d arirCls=%d lazerCls=%d",
                role, hitSafe ? 1 : 0, arirCls ? 1 : 0, lazerCls ? 1 : 0);

        // B11.7: wisp helper null-safe.
        const bool wispSafe = !ue_wrap::wisp::IsKillerWisp(nullptr);
        UE_LOGI("B11-A B11.7 role=%s wispSafe=%d", role, wispSafe ? 1 : 0);

        // B11.8: roach master class check.
        const bool roachCls = OI::ClassByName(L"cockroachMaster_C") != nullptr;
        UE_LOGI("B11-A B11.8 role=%s roachCls=%d", role, roachCls ? 1 : 0);

        g_step = 2;
        g_next = Clock::now() + std::chrono::seconds(2);
        return;
    }

    if (g_step == 2) {
        UE_LOGI("B11-A DONE role=%s", host ? "HOST" : "CLIENT");
        g_done = true;
    }
}

#include "b11_encounters.inl"
#include "b11_compare.inl"
}  // namespace

bool IsReference() { return Setting()=="reference"; }
void TickReference() {
    if (!g_done && IsReference()) Compare(true,true);
}

void Tick(net::Session& session) {
    if (g_done || !session.connected()) return;
    if (Mode()=="compare") {
        bool host=session.role()==net::Role::Host;
        if(host ? session.IsSlotWorldReady(1) && prop_snapshot::IsBracketClosed(1) :
            net_pump::HasAnnouncedWorldReady() && join_progress::CurrentPhase()==join_progress::Phase::Idle)
            Compare(false,host);
    }
    else if (Mode() == "b11_a") StepA(session, session.role() == net::Role::Host);
    else if (Mode()=="jip" && !roundDone) JoinView(session);
    else if (!Mode().empty()) Encounters(session);
}

}  // namespace coop::dev::b11_drill
