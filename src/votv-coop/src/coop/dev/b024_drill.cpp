// coop/dev/b024_drill.cpp -- see coop/dev/b024_drill.h.

#include "coop/dev/b024_drill.h"

#include "coop/config/config.h"
#include "coop/dev/container_pick.h"
#include "coop/dev/director/aimed_grab.h"
#include "coop/dev/drill_chat.h"
#include "coop/dev/drill_props.h"
#include "coop/element/registry.h"
#include "coop/interactables/garbage_sync.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/props/container_contents_sync.h"
#include "coop/props/container_record_edit.h"
#include "coop/props/container_target.h"
#include "coop/props/prop_throw.h"
#include "coop/props/prop_wire_parity.h"
#include "coop/session/join_progress.h"
#include "coop/session/net_pump.h"
#include "coop/session/teleport_client.h"

#include "ue_wrap/actors/container_inventory.h"
#include "ue_wrap/actors/container_view.h"
#include "ue_wrap/actors/inventory.h"
#include "ue_wrap/actors/inventory_item.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/engine_physics.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace coop::dev::b024_drill {
namespace {

namespace CC  = coop::props::container_contents_sync;
namespace CI  = ue_wrap::container_inventory;
namespace CP  = coop::dev::container_pick;
namespace CRE = coop::props::container_record_edit;
namespace CT  = coop::props::container_target;
namespace CV  = ue_wrap::container_view;
namespace DC  = coop::dev::drill_chat;
namespace DP  = coop::dev::drill_props;
namespace E   = ue_wrap::engine;
namespace EL  = coop::element;
namespace II  = ue_wrap::inventory_item;
namespace R   = ue_wrap::reflection;

constexpr const char* kBoxPrefix     = "b024 box ";
constexpr const char* kBurstDoneLine = "b024 burstdone";
constexpr const char* kOcPrefix      = "b024 oc ";
constexpr const char* kOcMovedPrefix = "b024 ocmoved ";
constexpr const char* kOcDoneLine    = "b024 ocdone";

constexpr const wchar_t* kFishPath     = L"/Game/objects/prop_fishSteak_10.prop_fishSteak_10_C";
constexpr const wchar_t* kOrderBoxPath = L"/Game/objects/prop_container_orderbox.prop_container_orderbox_C";

constexpr int kBurstTakes = 10;
constexpr int kSeedTarget = 12;

bool Enabled() {
    static const bool on = coop::config::ReadEnv("VOTVCOOP_B024_DRILL") == "1";
    return on;
}

bool GlueDrill() {
    static const bool on = coop::config::ReadEnv("VOTVCOOP_B025_GLUE") == "1";
    return on;
}

bool BreakDrill() {
    static const bool on = coop::config::ReadEnv("VOTVCOOP_B025_BREAK") == "1";
    return on;
}

bool Returning() {
    static const bool on = coop::config::ReadEnv("VOTVCOOP_B025_RETURN") == "1";
    return on;
}

int CountLivePropsOfClass(void* targetCls) {
    if (!targetCls) return -1;
    struct Ctx { void* cls; int count; } ctx{targetCls, 0};
    ue_wrap::object_index::ForEachInstance(targetCls, [](void* c, void* obj, int32_t) {
        auto& x = *static_cast<Ctx*>(c);
        if (!obj || !R::IsLive(obj)) return;
        if (R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
        if (R::ClassOf(obj) == x.cls) ++x.count;
    }, &ctx);
    return ctx.count;
}

float VecDist(const ue_wrap::FVector& a, const ue_wrap::FVector& b) {
    return std::sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y) + (a.Z - b.Z) * (a.Z - b.Z));
}

bool ReadImpactParams(void* prop, void*& compOut, float& healthOut, float& resOut) {
    compOut = nullptr;
    healthOut = 0.f;
    resOut = 0.f;
    if (!prop || !R::IsLive(prop)) return false;
    static int32_t sPhysOff = -2;
    if (sPhysOff == -2) {
        void* pCls = R::FindClass(L"prop_C");
        if (!pCls) return false;
        sPhysOff = R::FindPropertyOffset(pCls, L"physicsImpact");
    }
    if (sPhysOff < 0) return false;
    void* comp = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(prop) + sPhysOff);
    if (!comp || !R::IsLive(comp)) return false;
    void* cCls = R::ClassOf(comp);
    const int32_t hOff = R::FindPropertyOffset(cCls, L"health");
    const int32_t dOff = R::FindPropertyOffset(cCls, L"damageData");
    void* st = dOff >= 0 ? R::PropertyInnerStruct(cCls, L"damageData") : nullptr;
    const int32_t rOff = st ? R::FindPropertyOffsetByPrefix(st, L"damageResistance_") : -1;
    if (hOff < 0 || dOff < 0 || rOff < 0) return false;
    const auto* base = static_cast<const uint8_t*>(comp);
    std::memcpy(&healthOut, base + hOff, sizeof(healthOut));
    std::memcpy(&resOut, base + dOff + rOff, sizeof(resOut));
    compOut = comp;
    return true;
}

bool CallImpactDamage(void* prop, void* causer) {
    void* comp = nullptr;
    float h = 0.f, r = 0.f;
    if (!ReadImpactParams(prop, comp, h, r) || !comp) return false;
    void* const fn = R::FindFunction(R::ClassOf(comp), L"impactDamage");
    ue_wrap::ParamFrame f(fn);
    if (!fn || !f.valid()) return false;
    f.Set<float>(L"damage", 100000.f);
    f.Set<void*>(L"actor", causer);
    return ue_wrap::Call(comp, f);
}

bool ThrowCrateFromGrab(void* player, void* item) {
    const int32_t off = R::FindPropertyOffset(R::ClassOf(player), L"grabbing_component");
    void* comp = off >= 0 ? *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(player) + off) : nullptr;
    ue_wrap::FVector com{};
    if (!comp || !R::IsLive(comp) || !E::GetComponentCenterOfMass(comp, com)) return false;
    void* const traceFn = R::FindDispatchFunctionCached(R::ClassOf(player), L"traceThrow");
    ue_wrap::ParamFrame trace(traceFn);
    ue_wrap::FVector vel{};
    if (!traceFn || !trace.valid() || !trace.Set<bool>(L"debug", false) ||
        !trace.Set<ue_wrap::FVector>(L"weaponLocation", com) ||
        !trace.Set<ue_wrap::FVector>(L"cameraLocation", com) ||
        !ue_wrap::Call(player, trace) ||
        !trace.GetRaw(L"velocity_fromCamera", &vel, sizeof(vel))) return false;
    void* const shitFn = R::FindDispatchFunctionCached(R::ClassOf(player), L"throwShit");
    ue_wrap::ParamFrame shit(shitFn);
    if (!shitFn || !shit.valid() || !shit.Set<void*>(L"InputPin", comp) ||
        !shit.Set<ue_wrap::FVector>(L"NewVel", vel) || !ue_wrap::Call(player, shit)) return false;
    coop::director::CallWithPlayer(item, L"thrown", player);
    return coop::director::CallOnPlayer(player, L"dropGrabObject");
}

// B025 glue/break shared state.
void*    g_hGlueChildCls = nullptr;
int      g_hGlueClsCount0 = -1;
bool     g_hPongSent = false;
void*    g_hBreakCrate = nullptr;
uint32_t g_hBreakEid = 0;
void*    g_hBreakFishCls = nullptr;
int      g_hBreakFish0 = -1;
bool     g_hBreakAnnounced = false;
bool     g_hBreakSettling = false;
uint64_t g_hBreakSettleAt = 0;

int NonEmptyCount(void* inv) {
    std::vector<II::Item> recs;
    if (!CI::ReadContents(inv, recs, 4096)) return -1;
    int n = 0;
    for (const II::Item& r : recs) n += II::IsEmpty(r) ? 0 : 1;
    return n;
}

void* ResolveClass(const wchar_t* cls) {
    if (void* c = R::FindClass(cls)) return c;
    std::wstring leaf(cls);
    if (leaf.size() > 2 && leaf.compare(leaf.size() - 2, 2, L"_C") == 0) {
        leaf.resize(leaf.size() - 2);
    }
    const std::wstring path = L"/Game/objects/" + leaf + L"." + leaf + L"_C";
    return ue_wrap::asset_load::LoadObjectByPath(path.c_str());
}

bool SkipBox(void* actor) {
    if (CP::SkipLocked(actor)) return true;
    CI::PutTerms t{};
    if (!CI::ReadPutTerms(actor, t)) return true;
    if (t.ownerIsMailbox) return true;
    if (!t.infinite && t.maxVolume < 200.f) return true;
    return false;
}

bool ReadyHost(coop::net::Session& s) {
    if (!s.IsSlotWorldReady(1)) return false;
    return coop::players::Registry::Get().Local() != nullptr;
}

bool ReadyClient() {
    return coop::net_pump::HasAnnouncedWorldReady() &&
           coop::join_progress::CurrentPhase() == coop::join_progress::Phase::Idle &&
           coop::players::Registry::Get().Local() != nullptr;
}

// ---------- Host state ----------
enum class HPhase { WaitClient, SeedBox, WaitBurst, SetupOc, WaitGlueSync, MoveOc, WaitOcDone, Done };
HPhase   g_hPhase = HPhase::WaitClient;
uint32_t g_hBoxEid = 0;
int      g_hBoxStart = 0;
uint32_t g_hOcEid = 0;
uint32_t g_hChildEid = 0;
uint64_t g_hAtMs = 0;
bool     g_hBurstOk = false;
bool     g_hOcOk = false;

void HostFail(const char* why) {
    g_hPhase = HPhase::Done;
    UE_LOGW("[B024] host DONE FAIL: %s", why);
}

bool FindGluedOpenContainer(uint32_t& outOcEid, uint32_t& outChildEid, void*& outOc, void*& outChild,
                            bool& outIsGarbage) {
    void* ocBase = ue_wrap::object_index::ClassByName(L"prop_openContainer_C");
    void* garbCls = ue_wrap::object_index::ClassByName(L"prop_garbageContainer_C");
    if (!ocBase) return false;
    const int32_t itemsOff = R::FindPropertyOffset(ocBase, L"itemsInside");
    if (itemsOff < 0) return false;
    struct RawArr { void** data; int32_t num; int32_t max; };
    std::vector<EL::Registry::ActorIdPair> pairs;
    EL::Registry::Get().SnapshotActorsByType(EL::ElementType::Prop, pairs);
    bool haveFallback = false;
    for (const auto& pr : pairs) {
        if (!pr.actor || !R::IsLiveByIndex(pr.actor, pr.internalIdx)) continue;
        void* cls = R::ClassOf(pr.actor);
        if (!cls || !R::IsDescendantOfAny(cls, &ocBase, 1)) continue;
        static const bool baseOnly = coop::config::ReadEnv("VOTVCOOP_B024_BASE") == "1";
        if (baseOnly && cls != ocBase) continue;
        const auto* arr = reinterpret_cast<const RawArr*>(static_cast<const uint8_t*>(pr.actor) + itemsOff);
        if (!arr->data || arr->num <= 0 || arr->num > 256 || arr->num > arr->max) continue;
        for (int32_t i = 0; i < arr->num; ++i) {
            void* const ch = arr->data[i];
            if (!ch || !R::IsLive(ch)) continue;
            void* parent = nullptr;
            if (!E::GetAttachParentActor(ch, parent) || parent != pr.actor) continue;
            const auto childEid = EL::Registry::Get().EidForActor(ch);
            if (childEid == 0u || childEid == EL::kInvalidId ||
                static_cast<uint32_t>(childEid) == static_cast<uint32_t>(pr.id)) {
                continue;
            }
            const bool isGarb = garbCls && R::IsDescendantOfAny(cls, &garbCls, 1);
            if (!isGarb) {
                outOcEid = static_cast<uint32_t>(pr.id);
                outChildEid = static_cast<uint32_t>(childEid);
                outOc = pr.actor;
                outChild = ch;
                outIsGarbage = false;
                return true;
            }
            if (!haveFallback) {
                outOcEid = static_cast<uint32_t>(pr.id);
                outChildEid = static_cast<uint32_t>(childEid);
                outOc = pr.actor;
                outChild = ch;
                outIsGarbage = true;
                haveFallback = true;
            }
            break;
        }
    }
    return haveFallback;
}

void HostSeedBox() {
    void* player = coop::players::Registry::Get().Local();
    ue_wrap::FVector pLoc{};
    if (!player || !E::TryGetActorLocation(player, pLoc)) return;
    struct PickCtx { uint32_t eid = 0; void* actor = nullptr; };
    PickCtx best;
    std::vector<EL::Registry::ActorIdPair> pairs;
    EL::Registry::Get().SnapshotActorsByType(EL::ElementType::Prop, pairs);
    for (const auto& pr : pairs) {
        if (!pr.actor || !R::IsLiveByIndex(pr.actor, pr.internalIdx)) continue;
        if (!CI::IsContainer(pr.actor)) continue;
        void* inv = CI::InventoryOf(pr.actor);
        if (!inv || !CI::IsWorldInventory(inv)) continue;
        if (SkipBox(pr.actor)) continue;
        // Prefer a box that already has a usable record. An empty first
        // candidate used to make the whole drill depend on a floor trace.
        const int count = NonEmptyCount(inv);
        if (count < 0 || count > kSeedTarget || (count == 0 && best.actor)) continue;
        best.eid = static_cast<uint32_t>(pr.id);
        best.actor = pr.actor;
        if (count) break;
    }
    if (!best.actor) { HostFail("no suitable world container found"); return; }
    E::SetActorSimulatePhysics(best.actor, false);
    ue_wrap::FVector boxLoc{pLoc.X + 110.f, pLoc.Y, pLoc.Z + 10.f};
    E::SetActorLocation(best.actor, boxLoc);
    // Ensure at least kSeedTarget records using a real item template.
    void* inv = CI::InventoryOf(best.actor);
    std::vector<II::Item> recs;
    if (!CI::ReadContents(inv, recs, 4096)) { HostFail("could not read box contents"); return; }
    II::Item tmpl;
    bool haveTmpl = false;
    for (const II::Item& r : recs) {
        if (!II::IsEmpty(r)) { tmpl = r; haveTmpl = true; break; }
    }
    if (!haveTmpl) {
        // Some saves keep all usable test boxes empty. Copy just a record
        // from a loaded container; never remove an item from the donor.
        for (const auto& pr : pairs) {
            if (!pr.actor || !R::IsLiveByIndex(pr.actor, pr.internalIdx) || !CI::IsContainer(pr.actor)) continue;
            void* donor = CI::InventoryOf(pr.actor);
            std::vector<II::Item> rows;
            if (!donor || !CI::IsWorldInventory(donor) || !CI::ReadContents(donor, rows, 4096)) continue;
            for (const auto& r : rows) {
                if (II::IsEmpty(r) || CI::IsContainerItem(r) || II::ClassLeaf(r) == L"prop_C") continue;
                tmpl = r;
                tmpl.key.clear();
                tmpl.attachKey.clear();
                haveTmpl = true;
                break;
            }
            if (haveTmpl) break;
        }
    }
    if (!haveTmpl) {
        void* crowCls = ResolveClass(L"prop_crowbar_C");
        void* crow = nullptr;
        if (!crowCls ||
            DP::DropOnFloor(player, crowCls, nullptr, pLoc.X + 110.f, pLoc.Y + 40.f, pLoc.Z + 120.f,
                            400.f, 10.f, 20.f, &crow) != DP::Drop::Spawned ||
            !crow) {
            HostFail("could not spawn template item for box seeding");
            return;
        }
        if (!CI::AddItemAsObject(inv, crow)) {
            HostFail("AddItemAsObject failed on template crowbar");
            return;
        }
        if (!CI::ReadContents(inv, recs, 4096)) { HostFail("re-read failed after template insert"); return; }
        for (const II::Item& r : recs) {
            if (!II::IsEmpty(r)) { tmpl = r; haveTmpl = true; break; }
        }
    }
    if (!haveTmpl) { HostFail("template item missing after insert"); return; }
    int cur = NonEmptyCount(inv);
    while (cur >= 0 && cur < kSeedTarget) {
        II::Item copy = tmpl;
        copy.amount = 1;
        copy.posX = static_cast<float>((cur % 4) * 40);
        copy.posY = static_cast<float>((cur / 4) * 40);
        if (CRE::InsertAt(best.eid, static_cast<uint16_t>(recs.size()), copy) != CRE::EditResult::Done) {
            HostFail("InsertAt failed while seeding burst box");
            return;
        }
        ++cur;
    }
    CT::MarkWritten(best.eid);
    g_hBoxEid = best.eid;
    g_hBoxStart = NonEmptyCount(inv);
    char msg[64];
    std::snprintf(msg, sizeof(msg), "%s%u %d", kBoxPrefix, g_hBoxEid, g_hBoxStart);
    DC::Say(msg);
    UE_LOGI("[B024] host seeded box eid=%u count=%d at (%.1f,%.1f,%.1f)",
            g_hBoxEid, g_hBoxStart, boxLoc.X, boxLoc.Y, boxLoc.Z);
    g_hAtMs = ::GetTickCount64();
    g_hPhase = HPhase::WaitBurst;
}

void HostSetupOc() {
    void* oc = nullptr;
    void* child = nullptr;
    bool isGarb = false;
    if (!FindGluedOpenContainer(g_hOcEid, g_hChildEid, oc, child, isGarb)) {
        if (GlueDrill()) { HostFail("no glued prop_openContainer_C in this save"); return; }
        UE_LOGI("[B024] host no glued prop_openContainer_C in this save -- skipping oc arm");
        g_hOcOk = true;
        g_hPhase = HPhase::Done;
        UE_LOGI("[B024] host DONE PASS (burst=%d oc=skip)", g_hBurstOk ? 1 : 0);
        return;
    }
    E::SetActorSimulatePhysics(oc, false);
    if (GlueDrill()) {
        ue_wrap::FVector ocLoc{}, cLoc{};
        if (!E::TryGetActorLocation(oc, ocLoc) || !E::TryGetActorLocation(child, cLoc)) {
            HostFail("oc/child loc unreadable at setup");
            return;
        }
        g_hGlueChildCls = R::ClassOf(child);
        g_hGlueClsCount0 = CountLivePropsOfClass(g_hGlueChildCls);
        const ue_wrap::FVector rel{cLoc.X - ocLoc.X, cLoc.Y - ocLoc.Y, cLoc.Z - ocLoc.Z};
        UE_LOGI("[B025-GLUE] host init ocEid=%u childEid=%u childCls=%ls clsCount=%d rel=(%.1f,%.1f,%.1f)",
                g_hOcEid, g_hChildEid, R::ClassNameOf(child).c_str(), g_hGlueClsCount0, rel.X, rel.Y, rel.Z);
        char msg[128];
        std::snprintf(msg, sizeof(msg), "%s%u %u %.1f %.1f %.1f", kOcPrefix, g_hOcEid, g_hChildEid,
                      ocLoc.X, ocLoc.Y, ocLoc.Z);
        DC::Say(msg);
        g_hAtMs = ::GetTickCount64();
        g_hPhase = HPhase::WaitGlueSync;
        return;
    }
    UE_LOGI("[B024] host oc ready: class=%ls isGarbage=%d ocEid=%u childEid=%u gluedCount=%zu",
            R::ClassNameOf(oc).c_str(), isGarb ? 1 : 0, g_hOcEid, g_hChildEid,
            coop::garbage_sync::HostGluedCount());
    char msg[64];
    std::snprintf(msg, sizeof(msg), "%s%u %u", kOcPrefix, g_hOcEid, g_hChildEid);
    DC::Say(msg);
    g_hAtMs = ::GetTickCount64();
    g_hPhase = HPhase::WaitGlueSync;
}

void HostBreakTick() {
    const uint64_t now = ::GetTickCount64();
    if (!g_hBreakCrate) {
        void* me = coop::players::Registry::Get().Local();
        ue_wrap::FVector at{};
        if (!me || !E::TryGetActorLocation(me, at)) return;
        const ue_wrap::FVector fwd = E::GetActorForwardVector(me);
        const ue_wrap::FVector place{at.X + fwd.X * 110.f, at.Y + fwd.Y * 110.f, at.Z + 40.f};
        g_hBreakFishCls = ue_wrap::asset_load::LoadObjectByPath(kFishPath);
        if (!g_hBreakFishCls) { HostFail("could not load fish steak class"); return; }
        g_hBreakFish0 = CountLivePropsOfClass(g_hBreakFishCls);
        void* crate = nullptr;
        float health = 0.f, res = 0.f;
        void* comp = nullptr;
        if (void* orderCls = ue_wrap::asset_load::LoadObjectByPath(kOrderBoxPath)) {
            void* cand = E::SpawnActor(orderCls, place);
            if (cand && CI::IsContainer(cand) && CI::InventoryOf(cand) &&
                ReadImpactParams(cand, comp, health, res) && health > 0.f) {
                crate = cand;
            } else if (cand) {
                E::DestroyActor(cand);
            }
        }
        if (!crate) {
            std::vector<EL::Registry::ActorIdPair> pairs;
            EL::Registry::Get().SnapshotActorsByType(EL::ElementType::Prop, pairs);
            for (const auto& pr : pairs) {
                if (!pr.actor || !R::IsLiveByIndex(pr.actor, pr.internalIdx)) continue;
                if (!CI::IsContainer(pr.actor) || !CI::InventoryOf(pr.actor)) continue;
                if (!ReadImpactParams(pr.actor, comp, health, res) || health <= 0.f) continue;
                E::SetActorLocation(pr.actor, place);
                crate = pr.actor;
                break;
            }
        }
        if (!crate) { HostFail("no breakable container with health > 0"); return; }
        void* const inv = CI::InventoryOf(crate);
        CI::WriteContents(inv, {});
        for (int i = 0; i < 2; ++i) {
            void* fish = E::SpawnActor(g_hBreakFishCls, {place.X, place.Y, place.Z + 60.f});
            if (!fish || !CI::AddItemAsObject(inv, fish)) {
                HostFail("failed to seed fish into break crate");
                return;
            }
        }
        if (NonEmptyCount(inv) != 2 || CountLivePropsOfClass(g_hBreakFishCls) != g_hBreakFish0) {
            HostFail("break crate seed count mismatch");
            return;
        }
        g_hBreakCrate = crate;
        g_hAtMs = now;
        return;
    }
    if (!g_hBreakAnnounced) {
        const auto eid = EL::Registry::Get().EidForActor(g_hBreakCrate);
        if (eid == 0u || eid == EL::kInvalidId) {
            if (now - g_hAtMs > 15000) HostFail("break crate never received an eid");
            return;
        }
        g_hBreakEid = static_cast<uint32_t>(eid);
        CT::MarkWritten(g_hBreakEid);
        void* comp = nullptr;
        float health = 0.f, res = 0.f;
        ReadImpactParams(g_hBreakCrate, comp, health, res);
        ue_wrap::FVector hLoc{}, cLoc{};
        void* me = coop::players::Registry::Get().Local();
        if (me) E::TryGetActorLocation(me, hLoc);
        E::TryGetActorLocation(g_hBreakCrate, cLoc);
        UE_LOGI("[B025-BREAK] host ready eid=%u cls=%ls health=%.1f res=%.1f records=2 fish0=%d host=(%.0f,%.0f,%.0f) crate=(%.0f,%.0f,%.0f)",
                g_hBreakEid, R::ClassNameOf(g_hBreakCrate).c_str(), health, res, g_hBreakFish0,
                hLoc.X, hLoc.Y, hLoc.Z, cLoc.X, cLoc.Y, cLoc.Z);
        char msg[128];
        std::snprintf(msg, sizeof(msg), "b025 break ready %u %d %.1f %.1f %.1f", g_hBreakEid, g_hBreakFish0,
                      hLoc.X, hLoc.Y, hLoc.Z);
        DC::Say(msg);
        g_hBreakAnnounced = true;
        g_hAtMs = now;
        return;
    }
    if (!g_hBreakSettling) {
        if (DC::SeenHas("b025 break done")) {
            g_hBreakSettling = true;
            g_hBreakSettleAt = now;
        } else if (now - g_hAtMs > 90000) {
            HostFail("timed out waiting for client break done");
        }
        return;
    }
    if (now - g_hBreakSettleAt < 3000) return;
    const int crateAlive = EL::LivePropActor(g_hBreakEid) != nullptr ? 1 : 0;
    const int fishAfter = CountLivePropsOfClass(g_hBreakFishCls);
    const int delta = fishAfter - g_hBreakFish0;
    UE_LOGI("[B025-BREAK] host after eid=%u crateAlive=%d fish=%d->%d delta=%d",
            g_hBreakEid, crateAlive, g_hBreakFish0, fishAfter, delta);
    if (crateAlive == 0 && delta == 2) {
        g_hPhase = HPhase::Done;
        UE_LOGI("[B024] host DONE PASS (break=1)");
    } else {
        HostFail("break crate did not destroy cleanly with delta=2");
    }
}

void HostTick(coop::net::Session& s) {
    const uint64_t now = ::GetTickCount64();
    if (BreakDrill()) {
        if (g_hPhase == HPhase::WaitClient) {
            if (ReadyHost(s)) {
                if (g_hAtMs == 0) g_hAtMs = now;
                if (now - g_hAtMs >= 3000) { g_hAtMs = 0; g_hPhase = HPhase::SeedBox; }
            }
        } else if (g_hPhase == HPhase::SeedBox) {
            HostBreakTick();
        } else if (g_hPhase == HPhase::Done && !g_hPongSent && DC::PollDue() && DC::SeenHas("b025 break ping")) {
            const int crateAlive = EL::LivePropActor(g_hBreakEid) != nullptr ? 1 : 0;
            const int fishNow = CountLivePropsOfClass(g_hBreakFishCls);
            char msg[128];
            std::snprintf(msg, sizeof(msg), "b025 break pong %u %d %d %d", g_hBreakEid, g_hBreakFish0, crateAlive, fishNow);
            DC::Say(msg);
            g_hPongSent = true;
        }
        return;
    }
    switch (g_hPhase) {
    case HPhase::WaitClient:
        if (ReadyHost(s)) {
            if (g_hAtMs == 0) g_hAtMs = now;
            if (now - g_hAtMs >= 3000) g_hPhase = GlueDrill() ? HPhase::SetupOc : HPhase::SeedBox;
        }
        break;
    case HPhase::SeedBox:
        HostSeedBox();
        break;
    case HPhase::WaitBurst:
        if (DC::SeenHas(kBurstDoneLine)) {
            void* box = EL::LivePropActor(g_hBoxEid);
            void* inv = box ? CI::InventoryOf(box) : nullptr;
            const int after = inv ? NonEmptyCount(inv) : -1;
            const int expected = g_hBoxStart - kBurstTakes;
            UE_LOGI("[B024] host burst check eid=%u count=%d -> %d (expected %d)",
                    g_hBoxEid, g_hBoxStart, after, expected);
            if (after != expected) {
                HostFail("host container count after burst did not drop by 10");
                return;
            }
            g_hBurstOk = true;
            g_hPhase = HPhase::SetupOc;
        } else if (now - g_hAtMs > 45000) {
            HostFail("timed out waiting for client burst done");
        }
        break;
    case HPhase::SetupOc:
        HostSetupOc();
        break;
    case HPhase::WaitGlueSync:
        if (coop::garbage_sync::HostGluedCount() > 0 && now - g_hAtMs >= 2000 &&
            (!GlueDrill() || DC::SeenHas("b025 glue refused"))) {
            if (GlueDrill()) {
                void* oc = EL::LivePropActor(g_hOcEid);
                void* child = EL::LivePropActor(g_hChildEid);
                void* parent = nullptr;
                const int cnt = CountLivePropsOfClass(g_hGlueChildCls);
                if (!oc || !child || !E::GetAttachParentActor(child, parent) || parent != oc || cnt != g_hGlueClsCount0) {
                    HostFail("glue child detached or duplicated after refusal");
                    return;
                }
            }
            g_hPhase = HPhase::MoveOc;
        } else if (now - g_hAtMs > (GlueDrill() ? 45000 : 15000)) {
            HostFail(GlueDrill() ? "timed out waiting for client glue refusal" : "HostGluedCount never became > 0");
        }
        break;
    case HPhase::MoveOc: {
        void* oc = EL::LivePropActor(g_hOcEid);
        void* child = EL::LivePropActor(g_hChildEid);
        ue_wrap::FVector ocLoc{}, cLoc{};
        ue_wrap::FRotator ocRot{};
        if (!oc || !child || !E::TryGetActorLocation(oc, ocLoc) || !E::TryGetActorRotation(oc, ocRot)) {
            HostFail("oc/child lost before move");
            return;
        }
        const ue_wrap::FVector moved{ocLoc.X + 150.f, ocLoc.Y, ocLoc.Z};
        E::SetActorRootMovable(oc);
        E::SetActorLocation(oc, moved);
        // Send the parent's authoritative snap so CLIENT_1 moves its copy of oc and proves the glued child follows.
        coop::net::PropSnapPosPayload sp{};
        sp.eid = g_hOcEid;
        sp.locX = moved.X; sp.locY = moved.Y; sp.locZ = moved.Z;
        sp.rotPitch = ocRot.Pitch; sp.rotYaw = ocRot.Yaw; sp.rotRoll = ocRot.Roll;
        sp.physFlags = coop::garbage_sync::SnapPhysics(oc, coop::prop_wire_parity::PhysFlagsOf(oc));
        UE_LOGI("[B024] host parent simulation=%d flags=0x%02x", E::IsActorRootSimulatingPhysics(oc), sp.physFlags);
        s.SendReliableToSlot(1, coop::net::ReliableKind::PropSnapPos, &sp, sizeof(sp));
        if (!E::TryGetActorLocation(child, cLoc)) { HostFail("child loc unreadable after move"); return; }
        char msg[160];
        if (GlueDrill()) {
            const ue_wrap::FVector rel{cLoc.X - moved.X, cLoc.Y - moved.Y, cLoc.Z - moved.Z};
            const int cnt = CountLivePropsOfClass(g_hGlueChildCls);
            std::snprintf(msg, sizeof(msg), "%s%.1f %.1f %.1f %.1f %.1f %.1f", kOcMovedPrefix,
                          cLoc.X, cLoc.Y, cLoc.Z, rel.X, rel.Y, rel.Z);
            UE_LOGI("[B025-GLUE] host moved ocEid=%u childEid=%u child=(%.1f,%.1f,%.1f) rel=(%.1f,%.1f,%.1f) clsCount=%d",
                    g_hOcEid, g_hChildEid, cLoc.X, cLoc.Y, cLoc.Z, rel.X, rel.Y, rel.Z, cnt);
        } else {
            std::snprintf(msg, sizeof(msg), "%s%.1f %.1f %.1f", kOcMovedPrefix, cLoc.X, cLoc.Y, cLoc.Z);
        }
        DC::Say(msg);
        UE_LOGI("[B024] host moved oc +150cm; host child now at (%.1f,%.1f,%.1f)", cLoc.X, cLoc.Y, cLoc.Z);
        g_hAtMs = now;
        g_hPhase = HPhase::WaitOcDone;
        break;
    }
    case HPhase::WaitOcDone:
        if (DC::SeenHas(kOcDoneLine)) {
            void* child = EL::LivePropActor(g_hChildEid);
            ue_wrap::FVector at{};
            if (!child || !E::TryGetActorLocation(child, at)) { HostFail("child gone after move"); return; }
            UE_LOGI("[B024] host final child=(%.1f,%.1f,%.1f)", at.X, at.Y, at.Z);
            g_hOcOk = true;
            g_hPhase = HPhase::Done;
            UE_LOGI("[B024] host DONE PASS (burst=%d oc=%d)", g_hBurstOk ? 1 : 0, g_hOcOk ? 1 : 0);
        } else if (now - g_hAtMs > 25000) {
            HostFail("timed out waiting for client oc done");
        }
        break;
    case HPhase::Done:
        if (GlueDrill() && !g_hPongSent && DC::PollDue() && DC::SeenHas("b025 glue ping")) {
            void* oc = EL::LivePropActor(g_hOcEid);
            void* child = EL::LivePropActor(g_hChildEid);
            ue_wrap::FVector ocLoc{}, cLoc{};
            if (oc && child && E::TryGetActorLocation(oc, ocLoc) && E::TryGetActorLocation(child, cLoc)) {
                const ue_wrap::FVector rel{cLoc.X - ocLoc.X, cLoc.Y - ocLoc.Y, cLoc.Z - ocLoc.Z};
                const int cnt = CountLivePropsOfClass(g_hGlueChildCls);
                char msg[160];
                std::snprintf(msg, sizeof(msg), "b025 glue pong %u %u %.1f %.1f %.1f %.1f %.1f %.1f %d",
                              g_hOcEid, g_hChildEid, cLoc.X, cLoc.Y, cLoc.Z, rel.X, rel.Y, rel.Z, cnt);
                DC::Say(msg);
                g_hPongSent = true;
            }
        }
        break;
    }
}

// ---------- Client state ----------
enum class CPhase { WaitBox, WaitBurstSettle, WaitOc, WaitOcMoved, Done };
CPhase   g_cPhase = CPhase::WaitBox;
uint32_t g_cBoxEid = 0;
int      g_cBoxStart = 0;
uint32_t g_cOcEid = 0;
uint32_t g_cChildEid = 0;
uint64_t g_cAtMs = 0;
uint64_t g_movedAt = 0;
bool g_sampled = false;

void ClientFail(const char* why) {
    g_cPhase = CPhase::Done;
    UE_LOGW("[B024] client DONE FAIL: %s", why);
}

void ClientFireBurst() {
    void* box = EL::LivePropActor(g_cBoxEid);
    void* inv = box ? CI::InventoryOf(box) : nullptr;
    if (!box || !inv) { ClientFail("box actor/inventory missing"); return; }
    if (!CV::Open(box) || CV::Viewed() != box) {
        ClientFail("could not open inventory screen on burst box");
        return;
    }
    void* bag = CV::PlayerComponent();
    if (!bag) { ClientFail("player bag component missing"); return; }
    std::vector<II::Item> recs;
    if (!CI::ReadContents(inv, recs, 4096)) { ClientFail("could not read client box contents"); return; }
    void* const removeFn = R::FindDispatchFunctionCached(R::ClassOf(inv), L"removeInventoryItem");
    if (!removeFn) { ClientFail("removeInventoryItem unresolved"); return; }
    int fired = 0;
    const uint64_t t0 = ::GetTickCount64();
    for (int32_t i = static_cast<int32_t>(recs.size()) - 1; i >= 0 && fired < kBurstTakes; --i) {
        if (II::IsEmpty(recs[static_cast<size_t>(i)])) continue;
        // Fire removeInventoryItem via the real screen-open path; container_act_request watches it.
        if (!CI::AddItemAdvanced(bag, recs[static_cast<size_t>(i)])) {
            UE_LOGW("[B024] client bag refused copy #%d -- continuing burst with direct remove", fired);
        }
        ue_wrap::ParamFrame f(removeFn);
        if (!f.valid() || !f.Set<int32_t>(L"indexToRemove", i) || !f.Set<bool>(L"slotbar", false) ||
            !ue_wrap::Call(inv, f)) {
            ClientFail("removeInventoryItem call failed during burst");
            return;
        }
        ++fired;
    }
    const uint64_t elapsed = ::GetTickCount64() - t0;
    UE_LOGI("[B024] client fired %d rapid takes on eid=%u in %llu ms",
            fired, g_cBoxEid, static_cast<unsigned long long>(elapsed));
    if (fired != kBurstTakes) { ClientFail("could not fire all 10 takes"); return; }
    g_cAtMs = ::GetTickCount64();
    g_cPhase = CPhase::WaitBurstSettle;
}

void ClientTick() {
    if (!ReadyClient()) return;
    const uint64_t now = ::GetTickCount64();
    switch (g_cPhase) {
    case CPhase::WaitBox: {
        std::string rest;
        if (!DC::SeenRestOf(kBoxPrefix, &rest)) break;
        std::istringstream iss(rest);
        if (!(iss >> g_cBoxEid >> g_cBoxStart)) { ClientFail("malformed b024 box line"); return; }
        void* box = EL::LivePropActor(g_cBoxEid);
        void* inv = box ? CI::InventoryOf(box) : nullptr;
        if (!inv || NonEmptyCount(inv) < kBurstTakes) {
            if (g_cAtMs == 0) g_cAtMs = now;
            if (now - g_cAtMs > 15000) ClientFail("client mirror never received seeded box contents");
            break;
        }
        g_cBoxStart = NonEmptyCount(inv);
        ClientFireBurst();
        break;
    }
    case CPhase::WaitBurstSettle:
        if (now - g_cAtMs >= 4000) {
            CV::Close();
            void* box = EL::LivePropActor(g_cBoxEid);
            void* inv = box ? CI::InventoryOf(box) : nullptr;
            const int after = inv ? NonEmptyCount(inv) : -1;
            const int expected = g_cBoxStart - kBurstTakes;
            UE_LOGI("[B024] client burst settled eid=%u count=%d -> %d (expected %d)",
                    g_cBoxEid, g_cBoxStart, after, expected);
            if (after != expected) {
                ClientFail("client container count did not settle to start-10");
                return;
            }
            DC::Say(kBurstDoneLine);
            g_cAtMs = now;
            g_cPhase = CPhase::WaitOc;
        }
        break;
    case CPhase::WaitOc: {
        std::string rest;
        if (!DC::SeenRestOf(kOcPrefix, &rest)) {
            if (now - g_cAtMs > 30000) ClientFail("timed out waiting for b024 oc");
            break;
        }
        std::istringstream iss(rest);
        if (!(iss >> g_cOcEid >> g_cChildEid)) { ClientFail("malformed b024 oc line"); return; }
        g_cAtMs = now;
        g_cPhase = CPhase::WaitOcMoved;
        break;
    }
    case CPhase::WaitOcMoved: {
        std::string rest;
        if (!DC::SeenRestOf(kOcMovedPrefix, &rest)) {
            if (now - g_cAtMs > 30000) ClientFail("timed out waiting for b024 ocmoved");
            break;
        }
        if (g_movedAt == 0) { g_movedAt = now; break; }
        if (now - g_movedAt < (g_sampled ? 6000 : 1500)) break;
        float hx = 0.f, hy = 0.f, hz = 0.f;
        std::istringstream iss(rest);
        if (!(iss >> hx >> hy >> hz)) { ClientFail("malformed b024 ocmoved line"); return; }
        void* oc = EL::LivePropActor(g_cOcEid);
        void* child = EL::LivePropActor(g_cChildEid);
        void* parent = nullptr;
        const bool attached = oc && child && E::GetAttachParentActor(child, parent) && parent == oc;
        ue_wrap::FVector cLoc{};
        const bool gotLoc = child && E::TryGetActorLocation(child, cLoc);
        const float dist = gotLoc ? std::sqrt((cLoc.X - hx) * (cLoc.X - hx) +
                                              (cLoc.Y - hy) * (cLoc.Y - hy) +
                                              (cLoc.Z - hz) * (cLoc.Z - hz))
                                  : 99999.f;
        UE_LOGI("[B024] client oc check ocEid=%u childEid=%u attached=%d dist=%.1fcm (client=%.1f,%.1f,%.1f host=%.1f,%.1f,%.1f)",
                g_cOcEid, g_cChildEid, attached ? 1 : 0, dist, cLoc.X, cLoc.Y, cLoc.Z, hx, hy, hz);
        UE_LOGI("[B024] client parent simulation=%d after=%llu", oc && E::IsActorRootSimulatingPhysics(oc),
                static_cast<unsigned long long>(now - g_movedAt));
        if (!attached || !(dist <= 35.f)) {
            ClientFail("open-container glued child did not follow container on client");
            return;
        }
        if (!g_sampled) { g_sampled = true; break; }
        DC::Say(kOcDoneLine);
        g_cPhase = CPhase::Done;
        UE_LOGI("[B024] client DONE PASS");
        break;
    }
    case CPhase::Done:
        break;
    }
}

// B025 client glue/break state.
enum class GPhase { WaitOc, WaitAttach, PoseSettle, RefusedSettle, WaitMoved, PingWait, Done };
GPhase   g_gPhase = GPhase::WaitOc;
ue_wrap::FVector g_gOcLoc{};
int      g_gBag0 = -1;
int      g_gClsCount0 = -1;
void*    g_gChildCls = nullptr;
bool     g_gPingSent = false;

enum class KPhase { WaitReady, WaitMirror, Grab, WaitHit2, Settle, PingWait, Done };
KPhase   g_kPhase = KPhase::WaitReady;
uint32_t g_kCrateEid = 0;
int      g_kHostFish0 = 0;
int      g_kClientFish0 = -1;
void*    g_kFishCls = nullptr;
uint64_t g_kHit1Ms = 0;
uint16_t g_kSeq = 0;
bool     g_kPingSent = false;
std::unique_ptr<coop::director::AimedGrab> g_kGrab;

void ClientGlueTick() {
    if (!ReadyClient()) return;
    const uint64_t now = ::GetTickCount64();
    if (Returning()) {
        if (g_gPhase == GPhase::Done) return;
        if (g_cAtMs == 0) g_cAtMs = now;
        if (!g_gPingSent) {
            if (now - g_cAtMs < 5000) return;
            DC::Say("b025 glue ping");
            g_gPingSent = true;
            g_cAtMs = now;
            return;
        }
        std::string rest;
        if (!DC::SeenRestOf("b025 glue pong ", &rest)) {
            if (now - g_cAtMs > 25000) { g_gPhase = GPhase::Done; ClientFail("glue return pong timeout"); }
            return;
        }
        uint32_t ocEid = 0, childEid = 0;
        float hx = 0, hy = 0, hz = 0, rx = 0, ry = 0, rz = 0;
        int hostCnt = -1;
        std::istringstream iss(rest);
        if (!(iss >> ocEid >> childEid >> hx >> hy >> hz >> rx >> ry >> rz >> hostCnt)) {
            g_gPhase = GPhase::Done;
            ClientFail("malformed glue pong");
            return;
        }
        void* oc = EL::LivePropActor(ocEid);
        void* child = EL::LivePropActor(childEid);
        void* parent = nullptr;
        ue_wrap::FVector ocLoc{}, cLoc{};
        const bool attached = oc && child && E::GetAttachParentActor(child, parent) && parent == oc;
        const bool got = oc && child && E::TryGetActorLocation(oc, ocLoc) && E::TryGetActorLocation(child, cLoc);
        const float dist = got ? VecDist(cLoc, {hx, hy, hz}) : 99999.f;
        const float relDist = got ? VecDist({cLoc.X - ocLoc.X, cLoc.Y - ocLoc.Y, cLoc.Z - ocLoc.Z}, {rx, ry, rz}) : 99999.f;
        const int bagNow = ue_wrap::inventory::LivePersonalStoreCount();
        const int cntNow = child ? CountLivePropsOfClass(R::ClassOf(child)) : -1;
        UE_LOGI("[B025-GLUE] return ocEid=%u childEid=%u attached=%d dist=%.1fcm relDist=%.1fcm bag=%d clsCount=%d hostCount=%d",
                ocEid, childEid, attached ? 1 : 0, dist, relDist, bagNow, cntNow, hostCnt);
        g_gPhase = GPhase::Done;
        if (attached && dist <= 10.f && relDist <= 5.f && cntNow == hostCnt) {
            UE_LOGI("[B024] client DONE PASS");
        } else {
            ClientFail("glue return verification failed");
        }
        return;
    }
    switch (g_gPhase) {
    case GPhase::WaitOc: {
        std::string rest;
        if (!DC::SeenRestOf(kOcPrefix, &rest)) break;
        std::istringstream iss(rest);
        if (!(iss >> g_cOcEid >> g_cChildEid >> g_gOcLoc.X >> g_gOcLoc.Y >> g_gOcLoc.Z)) {
            g_gPhase = GPhase::Done;
            ClientFail("malformed glue oc line");
            return;
        }
        g_cAtMs = now;
        g_gPhase = GPhase::WaitAttach;
        break;
    }
    case GPhase::WaitAttach: {
        void* oc = EL::LivePropActor(g_cOcEid);
        void* child = EL::LivePropActor(g_cChildEid);
        void* parent = nullptr;
        if (oc && child && E::GetAttachParentActor(child, parent) && parent == oc) {
            void* me = coop::players::Registry::Get().Local();
            ue_wrap::FVector curOc{};
            if (!me || !E::TryGetActorLocation(oc, curOc)) {
                g_gPhase = GPhase::Done;
                ClientFail("oc/player loc unreadable on client");
                return;
            }
            coop::teleport_client::ApplyLocally({curOc.X + 80.f, curOc.Y, curOc.Z + 10.f, 0.f, 0.f, 0.f});
            g_gChildCls = R::ClassOf(child);
            g_gBag0 = ue_wrap::inventory::LivePersonalStoreCount();
            g_gClsCount0 = CountLivePropsOfClass(g_gChildCls);
            g_cAtMs = now;
            g_gPhase = GPhase::PoseSettle;
        } else if (now - g_cAtMs > 15000) {
            g_gPhase = GPhase::Done;
            ClientFail("timed out waiting for glue attach on client");
        }
        break;
    }
    case GPhase::PoseSettle: {
        if (now - g_cAtMs < 4500) break;
        void* me = coop::players::Registry::Get().Local();
        void* child = EL::LivePropActor(g_cChildEid);
        if (!me || !child) { g_gPhase = GPhase::Done; ClientFail("missing player/child before pocket"); return; }
        ue_wrap::FVector meLoc{}, chLoc{};
        E::TryGetActorLocation(me, meLoc);
        E::TryGetActorLocation(child, chLoc);
        bool collected = false;
        E::CallMainPlayerAddObjectToInventory(me, child, collected);
        UE_LOGI("[B025-GLUE] client asked pocket collected=%d dist=%.1fcm me=(%.0f,%.0f,%.0f) child=(%.0f,%.0f,%.0f)",
                collected ? 1 : 0, VecDist(meLoc, chLoc), meLoc.X, meLoc.Y, meLoc.Z, chLoc.X, chLoc.Y, chLoc.Z);
        g_cAtMs = now;
        g_gPhase = GPhase::RefusedSettle;
        break;
    }
    case GPhase::RefusedSettle: {
        if (now - g_cAtMs < 3500) break;
        void* oc = EL::LivePropActor(g_cOcEid);
        void* child = EL::LivePropActor(g_cChildEid);
        void* parent = nullptr;
        const bool attached = oc && child && E::GetAttachParentActor(child, parent) && parent == oc;
        const int bagNow = ue_wrap::inventory::LivePersonalStoreCount();
        const int cntNow = CountLivePropsOfClass(g_gChildCls);
        UE_LOGI("[B025-GLUE] client refused ocEid=%u childEid=%u attached=%d bag=%d->%d clsCount=%d->%d",
                g_cOcEid, g_cChildEid, attached ? 1 : 0, g_gBag0, bagNow, g_gClsCount0, cntNow);
        if (!attached || bagNow != g_gBag0 || cntNow != g_gClsCount0) {
            g_gPhase = GPhase::Done;
            ClientFail("glue refusal altered attachment/bag/class count");
            return;
        }
        DC::Say("b025 glue refused");
        g_cAtMs = now;
        g_gPhase = GPhase::WaitMoved;
        break;
    }
    case GPhase::WaitMoved: {
        std::string rest;
        if (!DC::SeenRestOf(kOcMovedPrefix, &rest)) {
            if (now - g_cAtMs > 30000) { g_gPhase = GPhase::Done; ClientFail("timed out waiting for glue moved"); }
            break;
        }
        if (g_movedAt == 0) { g_movedAt = now; break; }
        if (now - g_movedAt < (g_sampled ? 6000 : 1500)) break;
        float hx = 0, hy = 0, hz = 0, rx = 0, ry = 0, rz = 0;
        std::istringstream iss(rest);
        if (!(iss >> hx >> hy >> hz >> rx >> ry >> rz)) {
            g_gPhase = GPhase::Done;
            ClientFail("malformed glue moved line");
            return;
        }
        void* oc = EL::LivePropActor(g_cOcEid);
        void* child = EL::LivePropActor(g_cChildEid);
        void* parent = nullptr;
        ue_wrap::FVector ocLoc{}, cLoc{};
        const bool attached = oc && child && E::GetAttachParentActor(child, parent) && parent == oc;
        const bool got = oc && child && E::TryGetActorLocation(oc, ocLoc) && E::TryGetActorLocation(child, cLoc);
        const float dist = got ? VecDist(cLoc, {hx, hy, hz}) : 99999.f;
        const float relDist = got ? VecDist({cLoc.X - ocLoc.X, cLoc.Y - ocLoc.Y, cLoc.Z - ocLoc.Z}, {rx, ry, rz}) : 99999.f;
        const int bagNow = ue_wrap::inventory::LivePersonalStoreCount();
        const int cntNow = CountLivePropsOfClass(g_gChildCls);
        UE_LOGI("[B025-GLUE] client moved ocEid=%u childEid=%u attached=%d dist=%.1fcm relDist=%.1fcm bag=%d clsCount=%d",
                g_cOcEid, g_cChildEid, attached ? 1 : 0, dist, relDist, bagNow, cntNow);
        if (!attached || dist > 10.f || relDist > 5.f || bagNow != g_gBag0 || cntNow != g_gClsCount0) {
            g_gPhase = GPhase::Done;
            ClientFail("glue child did not track moved parent accurately");
            return;
        }
        if (!g_sampled) { g_sampled = true; break; }
        DC::Say(kOcDoneLine);
        g_gPhase = GPhase::Done;
        UE_LOGI("[B024] client DONE PASS");
        break;
    }
    case GPhase::PingWait:
    case GPhase::Done:
        break;
    }
}

void ClientBreakTick() {
    if (!ReadyClient()) return;
    const uint64_t now = ::GetTickCount64();
    if (!g_kFishCls) g_kFishCls = ue_wrap::asset_load::LoadObjectByPath(kFishPath);
    if (Returning()) {
        if (g_kPhase == KPhase::Done) return;
        if (g_cAtMs == 0) g_cAtMs = now;
        if (!g_kPingSent) {
            if (now - g_cAtMs < 5000) return;
            DC::Say("b025 break ping");
            g_kPingSent = true;
            g_cAtMs = now;
            return;
        }
        std::string rest;
        if (!DC::SeenRestOf("b025 break pong ", &rest)) {
            if (now - g_cAtMs > 25000) { g_kPhase = KPhase::Done; ClientFail("break return pong timeout"); }
            return;
        }
        uint32_t eid = 0;
        int fish0 = 0, hostAlive = 1, hostFish = -1;
        std::istringstream iss(rest);
        if (!(iss >> eid >> fish0 >> hostAlive >> hostFish)) {
            g_kPhase = KPhase::Done;
            ClientFail("malformed break pong");
            return;
        }
        const int crateAlive = EL::LivePropActor(eid) != nullptr ? 1 : 0;
        const int fishNow = CountLivePropsOfClass(g_kFishCls);
        const int expected = fish0 + 2;
        UE_LOGI("[B025-BREAK] return eid=%u crateAlive=%d hostAlive=%d fish=%d hostFish=%d expected=%d",
                eid, crateAlive, hostAlive, fishNow, hostFish, expected);
        g_kPhase = KPhase::Done;
        if (crateAlive == 0 && hostAlive == 0 && fishNow == expected && hostFish == expected) {
            UE_LOGI("[B024] client DONE PASS");
        } else {
            ClientFail("break return verification failed");
        }
        return;
    }
    switch (g_kPhase) {
    case KPhase::WaitReady: {
        std::string rest;
        if (!DC::SeenRestOf("b025 break ready ", &rest)) break;
        std::istringstream iss(rest);
        float hx = 0.f, hy = 0.f, hz = 0.f;
        if (!(iss >> g_kCrateEid >> g_kHostFish0)) {
            g_kPhase = KPhase::Done;
            ClientFail("malformed break ready line");
            return;
        }
        if (iss >> hx >> hy >> hz) g_gOcLoc = {hx, hy, hz};
        g_cAtMs = now;
        g_kPhase = KPhase::WaitMirror;
        break;
    }
    case KPhase::WaitMirror: {
        void* crate = EL::LivePropActor(g_kCrateEid);
        void* inv = crate ? CI::InventoryOf(crate) : nullptr;
        if (crate && inv && NonEmptyCount(inv) == 2) {
            void* me = coop::players::Registry::Get().Local();
            ue_wrap::FVector meLoc{}, cLoc{};
            if (!me || !E::TryGetActorLocation(me, meLoc) || !E::TryGetActorLocation(crate, cLoc)) {
                g_kPhase = KPhase::Done;
                ClientFail("break crate/player missing");
                return;
            }
            const float dist = VecDist(meLoc, cLoc);
            if (dist > 220.f && (g_gOcLoc.X != 0.f || g_gOcLoc.Y != 0.f)) {
                E::TeleportTo(me, g_gOcLoc, ue_wrap::FRotator{});
            }
            UE_LOGI("[B025-BREAK] client aiming eid=%u dist=%.1fcm me=(%.0f,%.0f,%.0f) crate=(%.0f,%.0f,%.0f) host=(%.0f,%.0f,%.0f)",
                    g_kCrateEid, dist, meLoc.X, meLoc.Y, meLoc.Z, cLoc.X, cLoc.Y, cLoc.Z,
                    g_gOcLoc.X, g_gOcLoc.Y, g_gOcLoc.Z);
            g_kClientFish0 = CountLivePropsOfClass(g_kFishCls);
            g_kGrab = std::make_unique<coop::director::AimedGrab>(me, crate);
            g_cAtMs = now;
            g_kPhase = KPhase::Grab;
        } else if (now - g_cAtMs > 20000) {
            g_kPhase = KPhase::Done;
            ClientFail("timed out waiting for break crate mirror with 2 records");
        }
        break;
    }
    case KPhase::Grab: {
        switch (g_kGrab->Tick()) {
        case coop::director::GrabState::Working:
            if (now - g_cAtMs > 25000) { g_kGrab.reset(); g_kPhase = KPhase::Done; ClientFail("grab timeout on break crate"); }
            return;
        case coop::director::GrabState::Failed: {
            void* me = coop::players::Registry::Get().Local();
            void* crate = EL::LivePropActor(g_kCrateEid);
            ue_wrap::FVector meLoc{}, cLoc{};
            if (me) E::TryGetActorLocation(me, meLoc);
            if (crate) E::TryGetActorLocation(crate, cLoc);
            void* hit = me ? E::ReadMainPlayerHitActor(me) : nullptr;
            UE_LOGW("[B025-BREAK] grab failed: %s (dist=%.1fcm hit=%p cls=%ls me=(%.0f,%.0f,%.0f) crate=(%.0f,%.0f,%.0f))",
                    g_kGrab->Why(), VecDist(meLoc, cLoc), hit, hit ? R::ClassNameOf(hit).c_str() : L"none",
                    meLoc.X, meLoc.Y, meLoc.Z, cLoc.X, cLoc.Y, cLoc.Z);
            g_kGrab.reset();
            g_kPhase = KPhase::Done;
            ClientFail("aimed grab failed on break crate");
            return;
        }
        case coop::director::GrabState::Grabbed:
            break;
        }
        g_kGrab.reset();
        void* me = coop::players::Registry::Get().Local();
        void* crate = EL::LivePropActor(g_kCrateEid);
        if (!me || !crate || !ThrowCrateFromGrab(me, crate)) {
            g_kPhase = KPhase::Done;
            ClientFail("throw failed on break crate");
            return;
        }
        g_kSeq = coop::prop_throw::SeqFor(crate);
        if (!coop::prop_throw::IsPending(crate) || g_kSeq == 0) {
            UE_LOGW("[B025-BREAK] crate throw not pending (seq=%u)", static_cast<unsigned>(g_kSeq));
        }
        CallImpactDamage(crate, crate);
        g_kHit1Ms = now;
        g_kPhase = KPhase::WaitHit2;
        break;
    }
    case KPhase::WaitHit2: {
        if (now - g_kHit1Ms < 40) break;
        void* crate = EL::LivePropActor(g_kCrateEid);
        if (crate) CallImpactDamage(crate, crate);
        UE_LOGI("[B025-BREAK] client fired 2 impactDamage calls gapMs=%llu seq=%u",
                static_cast<unsigned long long>(now - g_kHit1Ms), static_cast<unsigned>(g_kSeq));
        g_cAtMs = now;
        g_kPhase = KPhase::Settle;
        break;
    }
    case KPhase::Settle: {
        if (now - g_cAtMs < 5000) break;
        const int crateAlive = EL::LivePropActor(g_kCrateEid) != nullptr ? 1 : 0;
        const int fishAfter = CountLivePropsOfClass(g_kFishCls);
        const int delta = fishAfter - g_kClientFish0;
        UE_LOGI("[B025-BREAK] client after eid=%u crateAlive=%d fish=%d->%d delta=%d",
                g_kCrateEid, crateAlive, g_kClientFish0, fishAfter, delta);
        DC::Say("b025 break done");
        g_kPhase = KPhase::Done;
        if (crateAlive == 0 && delta == 2) {
            UE_LOGI("[B024] client DONE PASS");
        } else {
            ClientFail("break crate did not destroy cleanly with delta=2 on client");
        }
        break;
    }
    case KPhase::PingWait:
    case KPhase::Done:
        break;
    }
}

}  // namespace

void Tick(coop::net::Session& session) {
    if (!Enabled() || !session.running()) return;
    if (session.role() == coop::net::Role::Host) HostTick(session);
    else if (session.role() == coop::net::Role::Client) {
        if (GlueDrill()) ClientGlueTick();
        else if (BreakDrill()) ClientBreakTick();
        else ClientTick();
    }
}

void OnDisconnect() {
    if ((GlueDrill() || BreakDrill()) && g_hPhase == HPhase::Done) return;
    g_hPhase = HPhase::WaitClient;
    g_hBoxEid = 0;
    g_hBoxStart = 0;
    g_hOcEid = 0;
    g_hChildEid = 0;
    g_hAtMs = 0;
    g_hBurstOk = false;
    g_hOcOk = false;
    g_hGlueChildCls = nullptr;
    g_hGlueClsCount0 = -1;
    g_hPongSent = false;
    g_hBreakCrate = nullptr;
    g_hBreakEid = 0;
    g_hBreakFishCls = nullptr;
    g_hBreakFish0 = -1;
    g_hBreakAnnounced = false;
    g_hBreakSettling = false;
    g_hBreakSettleAt = 0;
    g_cPhase = CPhase::WaitBox;
    g_movedAt = 0;
    g_sampled = false;
    g_cBoxEid = 0;
    g_cBoxStart = 0;
    g_cOcEid = 0;
    g_cChildEid = 0;
    g_cAtMs = 0;
    g_gPhase = GPhase::WaitOc;
    g_gBag0 = -1;
    g_gClsCount0 = -1;
    g_gChildCls = nullptr;
    g_gPingSent = false;
    g_kPhase = KPhase::WaitReady;
    g_kCrateEid = 0;
    g_kHostFish0 = 0;
    g_kClientFish0 = -1;
    g_kFishCls = nullptr;
    g_kHit1Ms = 0;
    g_kSeq = 0;
    g_kPingSent = false;
    g_kGrab.reset();
}

}  // namespace coop::dev::b024_drill
