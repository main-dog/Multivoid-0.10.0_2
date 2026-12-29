// coop/props/chip_scrap_sync.cpp -- see coop/props/chip_scrap_sync.h.
//
// 0.10.0_2. actorChipPile_C::turnIntoScrap picks a scrap row by its `chipType` (a food, a prop by name, or a ball),
// mints it at the pile, K2_DestroyActor's the pile and plays shovelDig_Cue in 2D. mainPlayer_C's shovel notify `dig`
// calls it on the actorChipPile_C its trace hit; prop_rake_C calls it too.

#include "coop/props/chip_scrap_sync.h"

#include "coop/element/element.h"
#include "coop/element/registry.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/object_family.h"
#include "ue_wrap/engine/hit_result.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/world_instances.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>

namespace coop::chip_scrap_sync {
namespace {

namespace N  = coop::net;
namespace R  = ue_wrap::reflection;
namespace sg = ue_wrap::script_gate;
namespace E  = ue_wrap::engine;
namespace EL = coop::element;

UE_FACT_FN(kRowTurnIntoScrap, "chip_scrap_sync", L"actorChipPile_C", L"turnIntoScrap", Declared);

UE_FACT_FN(kShovelHit, "chip_scrap_sync", L"prop_shovel_C", L"shovelHit", Declared);
UE_FACT_FN(kRakeHit, "chip_scrap_sync", L"prop_rake_C", L"shovelHit", Declared);

constexpr const wchar_t* kPileClass = L"actorChipPile_C";
constexpr int kTag = 0x43485053;          // 'CHPS'
constexpr float kReachCm = 600.f;         // the sender's body to the pile (a shovel's trace is 2 m; a body lags)
constexpr float kPlaceCm = 150.f;         // the asked place to a pile with no element
constexpr uint64_t kGapMs = 250;          // four asks a second per sender

std::atomic<N::Session*> g_session{nullptr};
bool g_watched = false;
ue_wrap::CachedObjRef g_lastPile;
uint64_t g_lastSent = 0;
uint64_t g_lastAt[N::kMaxPeers] = {};

bool IsClient() {
    N::Session* const s = g_session.load(std::memory_order_acquire);
    return s && s->role() == N::Role::Client;
}

bool IsPile(void* obj) { return obj && R::IsLive(obj) && ue_wrap::prop::IsChipPile(obj) &&
    ue_wrap::world_identity::WorldOf(obj) == ue_wrap::world_identity::CurrentWorld(); }

float Dist2(const ue_wrap::FVector& a, const ue_wrap::FVector& b) {
    const float dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
    return dx * dx + dy * dy + dz * dz;
}

// CLIENT: the scoop is the host's to run.
sg::Verdict OnScrapPre(const sg::Call& call) {
    if (!IsClient() || !call.object) return sg::Verdict::Run;
    void* target = call.object;
    if (call.tag != kTag) {
        // The rake and the shovel can stop at the hit notification without
        // reaching the pile verb. Ground, digging and other targets stay native.
        const int off = R::FindParamOffset(call.function, L"Hit");
        const int size = R::FindParamSize(call.function, L"Hit");
        ue_wrap::hit_result::Hit hit{};
        if (!call.locals || off<0 || size<=0 ||
            !ue_wrap::hit_result::Parse(call.locals+off, size, &hit) || !hit.blocking ||
            !IsPile(hit.actor)) return sg::Verdict::Run;
        target = hit.actor;
    }
    // The shovel can invoke both shovelHit and turnIntoScrap in the
    // same trace. The rake can reach only the hit notification.
    const auto now=::GetTickCount64();
    if (g_lastPile.Get()==target && now-g_lastSent<kGapMs) return sg::Verdict::Cancel;
    N::Session* const s = g_session.load(std::memory_order_acquire);
    N::ChipScrapAskPayload p{};
    p.elementId = static_cast<uint32_t>(EL::Registry::Get().EidForActor(target));
    ue_wrap::FVector at{};
    if (!E::TryGetActorLocation(target, at)) return sg::Verdict::Cancel;
    p.x = at.X;
    p.y = at.Y;
    p.z = at.Z;
    const bool sent = s && s->connected() && s->SendReliableToSlot(0, N::ReliableKind::ChipScrapAsk, &p, sizeof(p));
    if (sent) { g_lastPile.Set(target); g_lastSent=now; }
    UE_LOGI("chip_scrap: this client scooped the trash pile eid=%u at (%.0f,%.0f,%.0f) -- asked of the host (sent=%d)",
            p.elementId, at.X, at.Y, at.Z, sent ? 1 : 0);
    return sg::Verdict::Cancel;
}

// A delayed duplicate for an already consumed element must never dig its
// neighbour. Position is only a fallback for a pile not bound at the sender.
void* Resolve(const N::ChipScrapAskPayload& p) {
    if (p.elementId && p.elementId != EL::kInvalidId) {
        void* a = EL::LivePropActor(p.elementId);
        return IsPile(a) ? a : nullptr;
    }
    struct Search {
        ue_wrap::FVector at;
        void* best = nullptr;
        float d = kPlaceCm * kPlaceCm;
    } search{{p.x, p.y, p.z}};
    namespace O = ue_wrap::object_index;
    static O::ClassFamily family;
    family.Visit(O::ClassByName(kPileClass), [](void* ctx, void* obj, int32_t idx) {
        auto& s = *static_cast<Search*>(ctx);
        ue_wrap::FVector q{};
        if (!ue_wrap::world_instances::IsTakeable(obj, idx, true, ue_wrap::world_identity::CurrentWorld())
            || !E::TryGetActorLocation(obj, q)) return;
        const float d = Dist2(q, s.at);
        if (d < s.d) { s.d = d; s.best = obj; }
    }, &search);
    return search.best;
}

}  // namespace

void Install(N::Session* session) { g_session.store(session, std::memory_order_release); }

void Tick() {
    N::Session* const s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || g_watched) return;
    if ((g_watched = sg::WatchName(kRowTurnIntoScrap, kTag, &OnScrapPre, nullptr) &&
                     sg::WatchName(kShovelHit, kTag+1, &OnScrapPre, nullptr) &&
                     sg::WatchName(kRakeHit, kTag+2, &OnScrapPre, nullptr)))
        UE_LOGI("chip_scrap: a trash pile's scoop (turnIntoScrap) is watched");
}

void OnAsk(uint8_t slot, const N::ChipScrapAskPayload& p) {
    if (slot < 1 || slot >= N::kMaxPeers) return;
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
        UE_LOGW("chip_scrap: slot %u's scoop refused: a place that is not a number", slot);
        return;
    }
    const uint64_t now = ::GetTickCount64();
    if (now - g_lastAt[slot] < kGapMs) {
        UE_LOGW("chip_scrap: slot %u's scoop refused: within %llu ms of its last", slot,
                static_cast<unsigned long long>(kGapMs));
        return;
    }
    g_lastAt[slot] = now;
    void* const pile = Resolve(p);
    if (!pile) {
        UE_LOGW("chip_scrap: slot %u's scoop of eid=%u refused: no trash pile here", slot, p.elementId);
        return;
    }
    coop::RemotePlayer* const rp = coop::players::Registry::Get().Puppet(slot);
    void* const body = rp ? rp->actor() : nullptr;
    ue_wrap::FVector bodyAt{}, pileAt{};
    if (!body || !E::TryGetActorLocation(body, bodyAt) || !E::TryGetActorLocation(pile, pileAt) ||
        Dist2(bodyAt, pileAt) > kReachCm * kReachCm) {
        UE_LOGW("chip_scrap: slot %u's scoop of eid=%u refused: its body is not within %.0f m of the pile", slot,
                p.elementId, kReachCm / 100.f);
        return;
    }
    ue_wrap::ParamFrame pf(R::FindDispatchFunction(R::ClassOf(pile), L"turnIntoScrap", nullptr));
    const bool ran = pf.valid() && ue_wrap::Call(pile, pf);
    UE_LOGI("chip_scrap: slot %u scooped the trash pile eid=%u -- the host's turnIntoScrap ran=%d", slot, p.elementId,
            ran ? 1 : 0);
}

void OnDisconnect() {
    g_lastPile.Set(nullptr); g_lastSent=0;
    for (uint64_t& t : g_lastAt) t = 0;
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::chip_scrap_sync
