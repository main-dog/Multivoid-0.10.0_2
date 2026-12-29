// coop/dev/b12_drill.cpp -- Real interactive live verification drills for Block B12.
// Controlled via env VOTVCOOP_B12_DRILL in {death, flare_solo, sleep, vitals, seats}.

#include "coop/dev/b12_drill.h"

#include "coop/config/config.h"
#include "coop/config/config_registry.h"
#include "coop/element/element.h"
#include "coop/element/registry.h"
#include "coop/interactables/cargo_lift_sync.h"
#include "coop/net/session.h"
#include "coop/player/chair_seat.h"
#include "coop/player/death_revive.h"
#include "coop/player/hunger_share.h"
#include "coop/player/nightmare_roll.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/player/sleep_rest.h"
#include "coop/player/sleep_sync.h"
#include "coop/props/prop_lifecycle.h"
#include "coop/session/net_pump.h"
#include "coop/world/world_speed_sync.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/actors/puppet.h"
#include "ue_wrap/actors/sleep.h"
#include "ue_wrap/actors/vitals.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/devices/appliance.h"
#include "ue_wrap/devices/cargo_lift.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/world/world_singleton.h"

#include <windows.h>

#include <chrono>
#include <cmath>
#include <string>
#include <vector>

namespace coop::dev::b12_drill {
namespace {

namespace AP = ue_wrap::appliance;
namespace CL = ue_wrap::cargo_lift;
namespace E = ue_wrap::engine;
namespace OI = ue_wrap::object_index;
namespace P = ue_wrap::prop;
namespace R = ue_wrap::reflection;
namespace SLP = ue_wrap::sleep;
namespace V = ue_wrap::vitals;
using Clock = std::chrono::steady_clock;
using ue_wrap::FVector;

std::string Setting() {
    static int s_init = 0;
    static std::string s_mode;
    if (!s_init) {
        s_init = 1;
        char buf[32]{};
        if (const auto len = ::GetEnvironmentVariableA("VOTVCOOP_B12_DRILL", buf, sizeof(buf)); len && len < sizeof(buf))
            s_mode = buf;
    }
    return s_mode;
}

bool g_done = false;
int g_step = 0;
Clock::time_point g_next{};
Clock::time_point g_deadline{};
bool g_sawDead = false;
bool g_sawRemoteRag = false;
bool g_sawRemoteCrouch = false;
bool g_sawRemoteChair = false;
bool g_sawMoving = false;
uint32_t g_reviveEnded0 = 0;
float g_burnBefore = 0.f;
float g_hpBefore = 0.f;
bool g_flareActive0 = false;
int g_burgerHostBefore = 0;
int g_burgerClientBefore = 0;
ue_wrap::CachedObjRef g_flareRef;
ue_wrap::CachedObjRef g_showerRef;
ue_wrap::CachedObjRef g_chairRef;
ue_wrap::CachedObjRef g_sitBoxRef;
ue_wrap::CachedObjRef g_liftRef;
ue_wrap::CachedObjRef g_crateRef;
std::wstring g_showerKey;
std::wstring g_chairKey;
FVector g_liftLoc0{};
float g_maxLiftDz = 0.f;
float g_maxPuppetZErr = 0.f;

int CountInstances(const wchar_t* clsName) {
    void* cls = OI::ClassByName(clsName);
    if (!cls) return 0;
    int count = 0;
    OI::ForEachInstance(cls, [](void* ctx, void* obj, int32_t) {
        if (!obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
        ++(*static_cast<int*>(ctx));
    }, &count);
    return count;
}

bool ReadBoolField(void* obj, const wchar_t* name, bool& out) {
    if (!obj || !R::IsLive(obj)) return false;
    int32_t off = -1;
    uint8_t mask = 0;
    if (!R::FindBoolProperty(R::ClassOf(obj), name, off, mask)) return false;
    out = (*(static_cast<const uint8_t*>(obj) + off) & mask) != 0;
    return true;
}

void* ReadObjField(void* obj, const wchar_t* name) {
    if (!obj || !R::IsLive(obj)) return nullptr;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off < 0) return nullptr;
    void* p = nullptr;
    std::memcpy(&p, static_cast<const uint8_t*>(obj) + off, sizeof(p));
    return (p && R::IsLive(p)) ? p : nullptr;
}

bool CallNoArgOrBool(void* obj, const wchar_t* name, const wchar_t* boolParam = nullptr, bool val = false) {
    if (!obj || !R::IsLive(obj)) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(obj), name);
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    if (boolParam) f.Set<bool>(boolParam, val);
    return ue_wrap::Call(obj, f);
}

bool CallPlayerUse(void* obj, void* player) {
    if (!obj || !R::IsLive(obj)) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(obj), L"player_use");
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    f.Set<void*>(L"player", player);
    return ue_wrap::Call(obj, f);
}

void WakeLocalIfSleeping() {
    if (!SLP::EnsureResolved() || !SLP::IsSleeping()) return;
    void* gm = ue_wrap::world_singleton::Gamemode();
    if (!gm) return;
    if (void* fn = R::FindDispatchFunctionCached(R::ClassOf(gm), L"wakeup")) {
        ue_wrap::ParamFrame f(fn);
        if (f.valid()) {
            f.Set<bool>(L"passOut", false);
            ue_wrap::Call(gm, f);
        }
    }
}

void* FindFirstShower() {
    void* cls = OI::ClassByName(L"prop_shower_C");
    if (!cls) return nullptr;
    void* best = nullptr;
    OI::ForEachInstance(cls, [](void* ctx, void* obj, int32_t) {
        if (*static_cast<void**>(ctx)) return;
        if (!obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
        *static_cast<void**>(ctx) = obj;
    }, &best);
    return best;
}

void* FindShowerByKey(const std::wstring& key) {
    void* cls = OI::ClassByName(L"prop_shower_C");
    if (!cls) return nullptr;
    struct Ctx { const std::wstring* key; void* out; };
    Ctx ctx{&key, nullptr};
    OI::ForEachInstance(cls, [](void* raw, void* obj, int32_t) {
        auto* c = static_cast<Ctx*>(raw);
        if (c->out || !obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
        if (AP::GetKeyString(obj) == *c->key) c->out = obj;
    }, &ctx);
    return ctx.out;
}

bool FindChairAndSitBox(void*& outSitBox, void*& outChair, std::wstring& outKey) {
    void* cls = OI::ClassByName(L"sitBox_C");
    if (!cls) return false;
    struct Ctx { void* sitBox = nullptr; void* chair = nullptr; std::wstring key; float bestDist = 1e18f; int bestTier = 0; };
    Ctx ctx;
    OI::ForEachInstance(cls, [](void* raw, void* obj, int32_t) {
        auto* c = static_cast<Ctx*>(raw);
        if (!obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
        void* owner = ReadObjField(obj, L"Owner");
        if (!owner) owner = E::ParentActorOf(obj);
        if (!owner || !R::IsLive(owner) || !P::IsDescendantOfProp(owner)) return;
        const std::wstring key = P::GetInteractableKeyString(owner);
        if (key.empty() || key == L"None") return;
        FVector loc{};
        if (!E::TryGetActorLocation(owner, loc)) return;
        const float dx = loc.X - 130.f, dy = loc.Y - 600.f, dz = loc.Z - 6565.f;
        const float dist = dx * dx + dy * dy + dz * dz;
        const std::wstring clsName = R::ClassNameOf(owner);
        const int tier = (clsName == L"prop_sitChair_C") ? 2 : (clsName == L"prop_sitFoldChair_C" ? 1 : 0);
        if (c->sitBox && (tier < c->bestTier || (tier == c->bestTier && (dist > c->bestDist || (dist == c->bestDist && key >= c->key)))))
            return;
        c->sitBox = obj;
        c->chair = owner;
        c->key = key;
        c->bestDist = dist;
        c->bestTier = tier;
    }, &ctx);
    if (!ctx.sitBox) return false;
    outSitBox = ctx.sitBox;
    outChair = ctx.chair;
    outKey = ctx.key;
    return true;
}

// =========================================================================
// 1. DEATH: CLIENT crouch wire + HOST lethal death/revive + flare Q-06
// =========================================================================
void StepDeath(net::Session& s, bool host) {
    (void)s;
    const char* role = host ? "HOST" : "CLIENT";
    auto& reg = players::Registry::Get();
    void* local = reg.Local();
    if (!local) return;
    if (Clock::now() < g_next) return;

    if (g_step == 0) {
        if (coop::death_revive::ArmReadyAfterPawnMs() < 0) return;
        if (!OI::ClassByName(L"prop_shower_C")) return;
        g_sawDead = false;
        g_sawRemoteRag = false;
        g_sawRemoteCrouch = false;
        g_reviveEnded0 = coop::death_revive::ScreenCleanupsEnded();
        if (!host) {
            const bool cOk = CallNoArgOrBool(local, L"Crouch", L"bClientSimulation", false);
            UE_LOGI("[B12-DEATH] role=CLIENT Crouch call ok=%d", cOk ? 1 : 0);
            g_deadline = Clock::now() + std::chrono::seconds(4);
            g_next = Clock::now() + std::chrono::milliseconds(500);
        } else {
            g_deadline = Clock::now() + std::chrono::seconds(12);
            g_next = Clock::now() + std::chrono::milliseconds(250);
        }
        g_step = 1;
        return;
    }

    if (g_step == 1) {
        if (!host) {
            const bool localCrouch = ue_wrap::puppet::ReadCharacterIsCrouched(local);
            if (!localCrouch && Clock::now() < g_deadline) {
                g_next = Clock::now() + std::chrono::milliseconds(250);
                return;
            }
            UE_LOGI("[B12-DEATH] role=CLIENT localCrouch=%d", localCrouch ? 1 : 0);
            g_step = 15;
            g_next = Clock::now() + std::chrono::seconds(10);
            return;
        }
        if (auto* p1 = reg.Puppet(1); p1 && p1->valid() && p1->IsCrouched()) {
            g_sawRemoteCrouch = true;
        }
        if (!g_sawRemoteCrouch && Clock::now() < g_deadline) {
            g_next = Clock::now() + std::chrono::milliseconds(250);
            return;
        }
        UE_LOGI("[B12-DEATH] role=HOST remoteCrouch=%d", g_sawRemoteCrouch ? 1 : 0);
        // Trigger HOST lethal death + revive (role-swapped from death04!)
        bool inv = false;
        if (E::ReadMainPlayerStartInvinc(local, inv) && inv) {
            E::WriteMainPlayerStartInvinc(local, false);
            UE_LOGI("[B12-DEATH] role=HOST cleared startInvinc=1 -> 0");
        }
        const bool dmgOk = E::InvokeAddPlayerDamage(local, 200.f, /*blood=*/true);
        UE_LOGI("[B12-DEATH] role=HOST InvokeAddPlayerDamage(200, true) ok=%d", dmgOk ? 1 : 0);
        g_step = 2;
        g_deadline = Clock::now() + std::chrono::seconds(28);
        g_next = Clock::now() + std::chrono::milliseconds(500);
        return;
    }

    if (g_step == 15) {
        // Hold crouch for 10 s so HOST definitely observes remoteCrouch=1.
        CallNoArgOrBool(local, L"UnCrouch", L"bClientSimulation", false);
        g_step = 2;
        g_deadline = Clock::now() + std::chrono::seconds(28);
        g_next = Clock::now() + std::chrono::milliseconds(250);
        return;
    }

    if (g_step == 2) {
        if (host) {
            bool rag = false, dead = false;
            E::ReadMainPlayerRagdollState(local, rag, dead);
            if (dead && !g_sawDead) {
                g_sawDead = true;
                UE_LOGI("[B12-DEATH] role=HOST observed dead=1 rag=%d", rag ? 1 : 0);
            }
            const uint32_t endedNow = coop::death_revive::ScreenCleanupsEnded();
            if (endedNow <= g_reviveEnded0 && Clock::now() < g_deadline) {
                g_next = Clock::now() + std::chrono::milliseconds(500);
                return;
            }
            float hp = 0.f;
            V::Read(V::Field::Health, &hp);
            UE_LOGI("[B12-DEATH] step=2 role=HOST sawDead=%d hp=%.1f rag=%d dead=%d cleanups=%u->%u",
                    g_sawDead ? 1 : 0, hp, rag ? 1 : 0, dead ? 1 : 0, g_reviveEnded0, endedNow);
            // Spawn & ignite prop_flare_C near host
            void* flareCls = OI::ClassByName(L"prop_flare_C");
            FVector loc{};
            E::TryGetActorLocation(local, loc);
            V::Read(V::Field::BurningTime, &g_burnBefore);
            V::Read(V::Field::Health, &g_hpBefore);
            void* flare = flareCls ? E::SpawnActor(flareCls, FVector{loc.X + 60.f, loc.Y, loc.Z + 10.f}) : nullptr;
            if (flare) {
                g_flareRef.Set(flare);
                ReadBoolField(flare, L"active", g_flareActive0);
                const bool igOk = CallNoArgOrBool(flare, L"ignite");
                UE_LOGI("[B12-DEATH] role=HOST flare spawned ignited=%d active0=%d", igOk ? 1 : 0, g_flareActive0 ? 1 : 0);
            } else {
                UE_LOGW("[B12-DEATH] role=HOST flare spawn failed cls=%p", flareCls);
            }
            g_step = 3;
            g_next = Clock::now() + std::chrono::seconds(4);
            return;
        }
        if (auto* p0 = reg.Puppet(0); p0 && p0->valid() && p0->IsRagdollDisplayed()) {
            if (!g_sawRemoteRag) {
                g_sawRemoteRag = true;
                UE_LOGI("[B12-DEATH] role=CLIENT observed HOST remoteRagdoll=1");
            }
        }
        if (!g_sawRemoteRag && Clock::now() < g_deadline) {
            g_next = Clock::now() + std::chrono::milliseconds(250);
            return;
        }
        float hp = 0.f;
        V::Read(V::Field::Health, &hp);
        UE_LOGI("[B12-DEATH] step=2 role=CLIENT remoteRagdoll=%d hp=%.1f", g_sawRemoteRag ? 1 : 0, hp);
        g_step = 3;
        g_next = Clock::now() + std::chrono::seconds(4);
        return;
    }

    if (g_step == 3) {
        if (host) {
            bool active1 = false;
            if (void* f = g_flareRef.Get()) ReadBoolField(f, L"active", active1);
            float burn1 = 0.f, hp1 = 0.f;
            V::Read(V::Field::BurningTime, &burn1);
            V::Read(V::Field::Health, &hp1);
            UE_LOGI("[B12-FLARE] role=HOST active=%d->%d burn=%.2f->%.2f hp=%.1f->%.1f",
                    g_flareActive0 ? 1 : 0, active1 ? 1 : 0, g_burnBefore, burn1, g_hpBefore, hp1);
        }
        UE_LOGI("B12-DEATH DONE role=%s", role);
        g_done = true;
    }
}

// =========================================================================
// 2. FLARE SOLO: Real Q-06 prop_flare_C spawn + ignite in vanilla -Solo
// =========================================================================
void StepFlareSolo() {
    void* local = players::Registry::Get().Local();
    if (!local || Clock::now() < g_next) return;
    if (g_step == 0) {
        void* flareCls = OI::ClassByName(L"prop_flare_C");
        if (!flareCls) return;
        FVector loc{};
        E::TryGetActorLocation(local, loc);
        V::Read(V::Field::BurningTime, &g_burnBefore);
        V::Read(V::Field::Health, &g_hpBefore);
        void* flare = E::SpawnActor(flareCls, FVector{loc.X + 50.f, loc.Y, loc.Z + 10.f});
        bool igOk = false;
        if (flare) {
            g_flareRef.Set(flare);
            ReadBoolField(flare, L"active", g_flareActive0);
            igOk = CallNoArgOrBool(flare, L"ignite");
        }
        UE_LOGI("[B12-FLARE] solo spawn=%d ignited=%d active0=%d burn0=%.2f hp0=%.1f",
                flare ? 1 : 0, igOk ? 1 : 0, g_flareActive0 ? 1 : 0, g_burnBefore, g_hpBefore);
        g_step = 1;
        g_next = Clock::now() + std::chrono::seconds(4);
        return;
    }
    bool active1 = false;
    if (void* f = g_flareRef.Get()) ReadBoolField(f, L"active", active1);
    float burn1 = 0.f, hp1 = 0.f;
    V::Read(V::Field::BurningTime, &burn1);
    V::Read(V::Field::Health, &hp1);
    UE_LOGI("[B12-FLARE] solo end active=%d->%d burn=%.2f->%.2f hp=%.1f->%.1f",
            g_flareActive0 ? 1 : 0, active1 ? 1 : 0, g_burnBefore, burn1, g_hpBefore, hp1);
    UE_LOGI("B12-FLARE DONE");
    g_done = true;
}

// =========================================================================
// 3. SLEEP: Real net.sleep_all=1 (alone -> both) + nightmare + WorldSpeed
// =========================================================================
void StepSleep(net::Session& s, bool host) {
    (void)s;
    const char* role = host ? "HOST" : "CLIENT";
    auto& reg = players::Registry::Get();
    void* local = reg.Local();
    if (!local || Clock::now() < g_next) return;

    if (g_step == 0) {
        if (!SLP::EnsureResolved()) return;
        const bool netSleepAll = coop::config::ResolveFlag(coop::config_registry::rows::net_sleep_all);
        UE_LOGI("[B12-SLEEP] start role=%s net_sleep_all=%d", role, netSleepAll ? 1 : 0);
        if (host) {
            V::Write(V::Field::Food, 80.f);
            V::Write(V::Field::Sleep, 60.f);
            SLP::SetDreamProbability(0.f);
            void* bed = SLP::FindBed();
            const bool callOk = bed && SLP::CallSleep(bed);
            UE_LOGI("[B12-SLEEP] role=HOST CallSleep bed=%p ok=%d", bed, callOk ? 1 : 0);
            g_next = Clock::now() + std::chrono::milliseconds(2500);
            g_step = 1;
        } else {
            // Wait for HOST to be asleep first so HOST's 'alone' check runs while CLIENT is awake.
            g_deadline = Clock::now() + std::chrono::seconds(15);
            g_next = Clock::now() + std::chrono::milliseconds(250);
            g_step = 10;
        }
        return;
    }

    if (g_step == 10) {
        // CLIENT waits until HOST is asleep (or fallback deadline), then pauses 3.5 s for HOST's alone log.
        if (coop::sleep_sync::PeerState(0) == coop::net::SleepPeerState::Awake && Clock::now() < g_deadline) {
            g_next = Clock::now() + std::chrono::milliseconds(250);
            return;
        }
        g_next = Clock::now() + std::chrono::milliseconds(3500);
        g_step = 1;
        return;
    }

    if (g_step == 1) {
        if (host) {
            const float dil = SLP::GetGlobalTimeDilation();
            const bool sleeping = SLP::IsSleeping();
            const bool resting = coop::sleep_rest::IsResting();
            const bool allAsleep = coop::sleep_sync::AllOccupiedAsleep();
            const bool allow = coop::sleep_sync::WorldSleepSpeedupAllowed();
            UE_LOGI("[B12-SLEEP] alone role=HOST sleeping=%d resting=%d allAsleep=%d allow=%d dil=%.2f",
                    sleeping ? 1 : 0, resting ? 1 : 0, allAsleep ? 1 : 0, allow ? 1 : 0, dil);
            g_step = 2;
            g_deadline = Clock::now() + std::chrono::seconds(18);
            g_next = Clock::now() + std::chrono::milliseconds(500);
            return;
        }
        V::Write(V::Field::Food, 80.f);
        V::Write(V::Field::Sleep, 60.f);
        void* bed = SLP::FindBed();
        const bool callOk = bed && SLP::CallSleep(bed);
        UE_LOGI("[B12-SLEEP] role=CLIENT CallSleep bed=%p ok=%d", bed, callOk ? 1 : 0);
        g_step = 2;
        g_next = Clock::now() + std::chrono::milliseconds(3500);
        return;
    }

    if (g_step == 2) {
        if (host) {
            const bool allAsleep = coop::sleep_sync::AllOccupiedAsleep();
            const float dil = SLP::GetGlobalTimeDilation();
            if ((!allAsleep || dil < 10.f) && Clock::now() < g_deadline) {
                g_next = Clock::now() + std::chrono::milliseconds(500);
                return;
            }
            const bool allow = coop::sleep_sync::WorldSleepSpeedupAllowed();
            UE_LOGI("[B12-SLEEP] both role=HOST allAsleep=%d allow=%d dil=%.2f",
                    allAsleep ? 1 : 0, allow ? 1 : 0, dil);
            g_step = 3;
            g_next = Clock::now() + std::chrono::seconds(4);
            return;
        }
        const bool nmOk = coop::nightmare_roll::TriggerForDrill();
        UE_LOGI("[B12-SLEEP] role=CLIENT nightmareOk=%d count=%u",
                nmOk ? 1 : 0, coop::nightmare_roll::TriggeredCount());
        g_step = 3;
        g_next = Clock::now() + std::chrono::seconds(3);
        return;
    }

    if (g_step == 3) {
        WakeLocalIfSleeping();
        if (host) {
            SLP::SetDreamProbability(-1.f);
            const bool setOk = SLP::SetGlobalTimeDilation(0.5f);
            UE_LOGI("[B12-SLEEP] HOST set dilation 0.5 ok=%d", setOk ? 1 : 0);
            g_next = Clock::now() + std::chrono::seconds(3);
        } else {
            g_next = Clock::now() + std::chrono::seconds(6);
        }
        g_step = 4;
        return;
    }

    if (g_step == 4) {
        if (host) {
            SLP::SetGlobalTimeDilation(1.0f);
            UE_LOGI("[B12-SLEEP] HOST restored dilation 1.0");
        }
        g_step = 5;
        g_next = Clock::now() + std::chrono::seconds(3);
        return;
    }

    UE_LOGI("B12-SLEEP DONE role=%s", role);
    g_done = true;
}

// =========================================================================
// 4. VITALS: Real net.hunger_shared=1 + vaccine + shower + burger isolation
// =========================================================================
void StepVitals(net::Session& s, bool host) {
    (void)s;
    const char* role = host ? "HOST" : "CLIENT";
    auto& reg = players::Registry::Get();
    if (!reg.Local() || Clock::now() < g_next) return;

    if (g_step == 0) {
        if (!OI::ClassByName(L"prop_shower_C")) return;
        AP::EnsureResolved();
        g_step = 1;
        g_next = Clock::now() + std::chrono::seconds(3);
        return;
    }

    if (g_step == 1) {
        float drain = 0.f;
        V::Read(V::Field::FoodDrain, &drain);
        const bool burgerPerPlayer = coop::prop_lifecycle::IsPerPlayerPropClass(L"prop_burgerHallucinate_C");
        UE_LOGI("[B12-VITALS] step=1 role=%s foodDrain=%.4f burgerPerPlayer=%d",
                role, drain, burgerPerPlayer ? 1 : 0);
        if (!host) {
            V::Write(V::Field::FoodDrain, 0.50f);
            UE_LOGI("[B12-VITALS] role=CLIENT vaccine set FoodDrain=0.50");
        }
        g_step = 2;
        g_next = Clock::now() + std::chrono::seconds(2);
        return;
    }

    if (g_step == 2) {
        if (!host) {
            float drainHeld = 0.f;
            V::Read(V::Field::FoodDrain, &drainHeld);
            UE_LOGI("[B12-VITALS] role=CLIENT vaccineHeld=%.4f", drainHeld);
            V::Write(V::Field::FoodDrain, 1.00f);
            // Toggle first shower ON via actionOptionIndex(5) so toggle_verbs fires!
            void* sh = FindFirstShower();
            if (sh) {
                g_showerRef.Set(sh);
                g_showerKey = AP::GetKeyString(sh);
                const int32_t utOff = R::FindPropertyOffset(R::ClassOf(sh), L"useType");
                if (utOff >= 0) {
                    const uint8_t zero = 0;
                    *(static_cast<uint8_t*>(sh) + utOff) = zero;
                }
                bool beforeOn = false, afterOn = false;
                AP::TryReadState(sh, beforeOn);
                const bool apOk = AP::CallAction(sh, reg.Local(), AP::kTapToggleAction);
                AP::TryReadState(sh, afterOn);
                UE_LOGI("[B12-VITALS] role=CLIENT shower='%ls' setOn ok=%d before=%d after=%d",
                        g_showerKey.c_str(), apOk ? 1 : 0, beforeOn ? 1 : 0, afterOn ? 1 : 0);
            }
        } else {
            g_burgerHostBefore = CountInstances(L"prop_burgerHallucinate_C");
        }
        g_step = 3;
        g_deadline = Clock::now() + std::chrono::seconds(8);
        g_next = Clock::now() + std::chrono::milliseconds(500);
        return;
    }

    if (g_step == 3) {
        if (!host) {
            float drainRestored = 0.f;
            V::Read(V::Field::FoodDrain, &drainRestored);
            UE_LOGI("[B12-VITALS] role=CLIENT vaccineRestored=%.4f", drainRestored);
            g_burgerClientBefore = CountInstances(L"prop_burgerHallucinate_C");
        } else {
            void* sh = FindFirstShower();
            bool on = false;
            std::wstring key;
            if (sh) {
                void* cls = OI::ClassByName(L"prop_shower_C");
                struct Ctx { bool anyOn = false; std::wstring key; };
                Ctx ctx;
                OI::ForEachInstance(cls, [](void* raw, void* obj, int32_t) {
                    if (!obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
                    bool s = false;
                    if (AP::TryReadState(obj, s) && s) {
                        auto* c = static_cast<Ctx*>(raw);
                        c->anyOn = true;
                        c->key = AP::GetKeyString(obj);
                    }
                }, &ctx);
                on = ctx.anyOn;
                key = ctx.anyOn ? ctx.key : AP::GetKeyString(sh);
            }
            if (!on && Clock::now() < g_deadline) {
                g_next = Clock::now() + std::chrono::milliseconds(400);
                return;
            }
            UE_LOGI("[B12-VITALS] role=HOST showerCheck key='%ls' hostOn=%d", key.c_str(), on ? 1 : 0);
            // Spawn host burgerHallucinate
            void* bCls = OI::ClassByName(L"prop_burgerHallucinate_C");
            FVector loc{};
            E::TryGetActorLocation(reg.Local(), loc);
            void* b = bCls ? E::SpawnActor(bCls, FVector{loc.X + 80.f, loc.Y, loc.Z + 20.f}) : nullptr;
            UE_LOGI("[B12-VITALS] role=HOST spawned burger=%d", b ? 1 : 0);
        }
        g_step = 4;
        g_next = Clock::now() + std::chrono::seconds(2);
        return;
    }

    if (g_step == 4) {
        const int burgers = CountInstances(L"prop_burgerHallucinate_C");
        UE_LOGI("[B12-VITALS] role=%s burgerCount=%d (after host spawn)", role, burgers);
        if (!host) {
            void* bCls = OI::ClassByName(L"prop_burgerHallucinate_C");
            FVector loc{};
            E::TryGetActorLocation(reg.Local(), loc);
            void* b = bCls ? E::SpawnActor(bCls, FVector{loc.X + 80.f, loc.Y, loc.Z + 20.f}) : nullptr;
            UE_LOGI("[B12-VITALS] role=CLIENT spawned burger=%d", b ? 1 : 0);
        }
        g_step = 5;
        g_next = Clock::now() + std::chrono::seconds(2);
        return;
    }

    const int burgers = CountInstances(L"prop_burgerHallucinate_C");
    UE_LOGI("[B12-VITALS] role=%s finalBurgerCount=%d", role, burgers);
    UE_LOGI("B12-VITALS DONE role=%s", role);
    g_done = true;
}

// =========================================================================
// 5. SEATS: Real chair sit + carry + client cargoLift call & ride w/ crate
// =========================================================================
void StepSeats(net::Session& s, bool host) {
    (void)s;
    const char* role = host ? "HOST" : "CLIENT";
    auto& reg = players::Registry::Get();
    void* local = reg.Local();
    if (!local || Clock::now() < g_next) return;

    if (g_step == 0) {
        if (!OI::ClassByName(L"cargoLift_C") || !OI::ClassByName(L"sitBox_C")) return;
        const auto lifts = CL::FindLifts();
        if (lifts.empty()) return;
        g_liftRef.Set(lifts[0]);
        CL::LiftState st{};
        CL::ReadState(lifts[0], st);
        g_liftLoc0 = st.platLoc;
        void* sb = nullptr;
        void* ch = nullptr;
        if (FindChairAndSitBox(sb, ch, g_chairKey)) {
            g_sitBoxRef.Set(sb);
            g_chairRef.Set(ch);
        }
        UE_LOGI("[B12-SEATS] start role=%s lifts=%zu liftKey='%ls' liftLoc=(%.1f,%.1f,%.1f) chairKey='%ls' chairCls='%ls'",
                role, lifts.size(), CL::KeyOf(lifts[0]).c_str(),
                g_liftLoc0.X, g_liftLoc0.Y, g_liftLoc0.Z, g_chairKey.c_str(),
                ch ? R::ClassNameOf(ch).c_str() : L"null");
        if (!host) {
            g_deadline = Clock::now() + std::chrono::seconds(8);
            g_step = 10;
            g_next = Clock::now() + std::chrono::milliseconds(250);
            return;
        }
        g_deadline = Clock::now() + std::chrono::seconds(14);
        g_step = 1;
        g_next = Clock::now() + std::chrono::milliseconds(500);
        return;
    }

    if (g_step == 10) {
        // CLIENT waits until the chosen chair's mirror exists with a valid eid before sitting.
        void* ch = g_chairRef.Get();
        void* sb = g_sitBoxRef.Get();
        if (!ch || !sb) {
            if (FindChairAndSitBox(sb, ch, g_chairKey)) {
                g_sitBoxRef.Set(sb);
                g_chairRef.Set(ch);
            }
        }
        const uint32_t eid = ch ? coop::element::Registry::Get().EidForActor(ch) : coop::element::kInvalidId;
        if ((!ch || !sb || eid == coop::element::kInvalidId) && Clock::now() < g_deadline) {
            g_next = Clock::now() + std::chrono::milliseconds(250);
            return;
        }
        if (ch && sb) {
            FVector cLoc{};
            E::TryGetActorLocation(ch, cLoc);
            E::SetActorLocation(local, FVector{cLoc.X, cLoc.Y, cLoc.Z + 95.f});
            const bool useOk = CallPlayerUse(sb, local);
            void* sitOn = nullptr;
            E::ReadMainPlayerSittingOn(local, sitOn);
            bool act4Ok = false, act5Ok = false, directSitOk = false;
            if (!sitOn) {
                act4Ok = AP::CallAction(sb, local, 4);
                E::ReadMainPlayerSittingOn(local, sitOn);
            }
            if (!sitOn) {
                act5Ok = AP::CallAction(sb, local, 5);
                E::ReadMainPlayerSittingOn(local, sitOn);
            }
            if (!sitOn) {
                if (void* fn = R::FindDispatchFunctionCached(R::ClassOf(local), L"sit")) {
                    ue_wrap::ParamFrame f(fn);
                    if (f.valid()) {
                        if (f.ParamOffset(L"sitBox") >= 0) f.Set<void*>(L"sitBox", sb);
                        else if (f.ParamOffset(L"seat") >= 0) f.Set<void*>(L"seat", sb);
                        else if (f.ParamOffset(L"actor") >= 0) f.Set<void*>(L"actor", ch);
                        else if (f.ParamOffset(L"target") >= 0) f.Set<void*>(L"target", sb);
                        else if (f.ParamOffset(L"sit") >= 0) f.Set<void*>(L"sit", sb);
                        else if (f.ParamOffset(L"NewParam") >= 0) f.Set<void*>(L"NewParam", sb);
                        else if (f.FrameSize() >= static_cast<int32_t>(sizeof(void*))) std::memcpy(f.data(), &sb, sizeof(void*));
                        directSitOk = ue_wrap::Call(local, f);
                        E::ReadMainPlayerSittingOn(local, sitOn);
                    }
                }
            }
            UE_LOGI("[B12-SEATS] role=CLIENT sitBox player_use ok=%d act4=%d act5=%d directSit=%d eid=%u sittingOn=%p cls='%ls'",
                    useOk ? 1 : 0, act4Ok ? 1 : 0, act5Ok ? 1 : 0, directSitOk ? 1 : 0,
                    eid, sitOn, R::ClassNameOf(ch).c_str());
        }
        g_deadline = Clock::now() + std::chrono::seconds(4);
        g_step = 1;
        g_next = Clock::now() + std::chrono::milliseconds(400);
        return;
    }

    if (g_step == 1) {
        if (!host) {
            const bool seated = coop::chair_seat::IsLocalSeated();
            if (!seated && Clock::now() < g_deadline) {
                g_next = Clock::now() + std::chrono::milliseconds(250);
                return;
            }
            UE_LOGI("[B12-SEATS] role=CLIENT localSeated=%d", seated ? 1 : 0);
            g_step = 16;
            g_next = Clock::now() + std::chrono::seconds(8);
            return;
        }
        if (auto* p1 = reg.Puppet(1); p1 && p1->valid() && p1->IsChairSeated()) {
            g_sawRemoteChair = true;
        }
        if (!g_sawRemoteChair && Clock::now() < g_deadline) {
            g_next = Clock::now() + std::chrono::milliseconds(250);
            return;
        }
        UE_LOGI("[B12-SEATS] role=HOST remoteChairSeated=%d", g_sawRemoteChair ? 1 : 0);
        if (void* ch = g_chairRef.Get()) {
            FVector cLoc{};
            if (E::TryGetActorLocation(ch, cLoc)) {
                E::SetActorLocation(ch, FVector{cLoc.X + 120.f, cLoc.Y, cLoc.Z});
                UE_LOGI("[B12-SEATS] role=HOST moved chair +120cm X");
            }
        }
        g_step = 15;
        g_next = Clock::now() + std::chrono::milliseconds(1500);
        return;
    }

    if (g_step == 16) {
        // CLIENT held seat for 8 s so HOST observed remoteChairSeated=1 and measured chairCarry.
        CallNoArgOrBool(local, L"unsit");
        CallNoArgOrBool(local, L"UnCrouch", L"bClientSimulation", false);
        g_step = 2;
        g_next = Clock::now() + std::chrono::milliseconds(300);
        return;
    }

    if (g_step == 15) {
        // Measure chairCarry puppetDist BEFORE teleporting either peer to the cargo lift.
        if (auto* p1 = reg.Puppet(1); p1 && p1->valid()) {
            FVector pLoc{}, cLoc{};
            if (p1->TryGetLocation(pLoc) && g_chairRef.Get() && E::TryGetActorLocation(g_chairRef.Get(), cLoc)) {
                const float dx = pLoc.X - cLoc.X, dy = pLoc.Y - cLoc.Y, dz = pLoc.Z - cLoc.Z;
                UE_LOGI("[B12-SEATS] role=HOST chairCarry puppetDist=%.1f cm", std::sqrt(dx * dx + dy * dy + dz * dz));
            }
        }
        g_step = 2;
        g_next = Clock::now() + std::chrono::milliseconds(200);
        return;
    }

    if (g_step == 2) {
        // Teleport onto cargo lift platform & spawn crate (host)
        FVector rideLoc{g_liftLoc0.X, g_liftLoc0.Y, g_liftLoc0.Z + 110.f};
        E::SetActorLocation(local, rideLoc);
        if (host) {
            void* crateCls = OI::ClassByName(L"prop_container_oldCrate_C");
            if (!crateCls) crateCls = OI::ClassByName(L"prop_fishSteak_10_C");
            void* crate = crateCls ? E::SpawnActor(crateCls, FVector{g_liftLoc0.X, g_liftLoc0.Y, g_liftLoc0.Z + 60.f}) : nullptr;
            if (crate) g_crateRef.Set(crate);
            UE_LOGI("[B12-SEATS] role=HOST liftRider placed crate=%d", crate ? 1 : 0);
        }
        g_step = 3;
        g_next = Clock::now() + std::chrono::seconds(3);
        return;
    }

    if (g_step == 3) {
        if (!host) {
            if (void* lift = g_liftRef.Get()) {
                // PR #118: cargoLift_C call button is actionOptionIndex(player, 4).
                const bool ok4 = CL::CallAction(lift, local, 4);
                UE_LOGI("[B12-SEATS] role=CLIENT lift CallAction(4) ok=%d", ok4 ? 1 : 0);
            }
        }
        g_maxLiftDz = 0.f;
        g_maxPuppetZErr = 0.f;
        g_sawMoving = false;
        g_deadline = Clock::now() + std::chrono::seconds(10);
        g_step = 4;
        g_next = Clock::now() + std::chrono::milliseconds(500);
        return;
    }

    if (g_step == 4) {
        if (void* lift = g_liftRef.Get()) {
            CL::LiftState st{};
            if (CL::ReadState(lift, st)) {
                const float dz = std::fabs(st.platLoc.Z - g_liftLoc0.Z);
                if (dz > g_maxLiftDz) g_maxLiftDz = dz;
                if (st.moving || dz > 2.f) g_sawMoving = true;
            }
        }
        if (Clock::now() < g_deadline) {
            g_next = Clock::now() + std::chrono::milliseconds(400);
            return;
        }
        FVector finalLoc = g_liftLoc0;
        if (void* lift = g_liftRef.Get()) {
            CL::LiftState st{};
            if (CL::ReadState(lift, st)) finalLoc = st.platLoc;
        }
        UE_LOGI("[B12-SEATS] role=%s liftDz=%.1f movingSeen=%d finalLoc=(%.1f,%.1f,%.1f)",
                role, g_maxLiftDz, g_sawMoving ? 1 : 0, finalLoc.X, finalLoc.Y, finalLoc.Z);
        UE_LOGI("B12-SEATS DONE role=%s", role);
        g_done = true;
    }
}

}  // namespace

void Tick(net::Session& session) {
    if (g_done) return;
    const std::string mode = Setting();
    if (mode.empty()) return;
    if (mode == "flare_solo") {
        StepFlareSolo();
        return;
    }
    if (!session.running() || !session.connected()) return;
    const bool host = session.role() == net::Role::Host;
    if (!host && g_step == 0 && !coop::net_pump::HasAnnouncedWorldReady()) return;
    if (host && g_step == 0 && (!players::Registry::Get().Puppet(1) || !players::Registry::Get().Puppet(1)->valid())) return;
    if (mode == "death") StepDeath(session, host);
    else if (mode == "sleep") StepSleep(session, host);
    else if (mode == "vitals") StepVitals(session, host);
    else if (mode == "seats") StepSeats(session, host);
}

void OnDisconnect() {
    g_done = false;
    g_step = 0;
    g_next = {};
    g_deadline = {};
    g_sawDead = false;
    g_sawRemoteRag = false;
    g_sawRemoteCrouch = false;
    g_sawRemoteChair = false;
    g_sawMoving = false;
    g_reviveEnded0 = 0;
    g_flareRef.Reset();
    g_showerRef.Reset();
    g_chairRef.Reset();
    g_sitBoxRef.Reset();
    g_liftRef.Reset();
    g_crateRef.Reset();
    g_showerKey.clear();
    g_chairKey.clear();
    g_maxLiftDz = 0.f;
    g_maxPuppetZErr = 0.f;
}

}  // namespace coop::dev::b12_drill
