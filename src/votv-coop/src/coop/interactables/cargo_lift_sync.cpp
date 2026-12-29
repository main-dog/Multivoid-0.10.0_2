// coop/interactables/cargo_lift_sync.cpp -- cargo lift sync, cargo claiming & puppet riding (RAW-432/190/555/607).

#include "coop/interactables/cargo_lift_sync.h"

#include "coop/element/element.h"
#include "coop/element/registry.h"
#include "coop/net/net_clock.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/prop_drive_host.h"
#include "coop/props/prop_key_index.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/cargo_lift.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace coop::cargo_lift_sync {
namespace {

namespace CL = ue_wrap::cargo_lift;
namespace E = ue_wrap::engine;
namespace R = ue_wrap::reflection;
namespace SG = ue_wrap::script_gate;

UE_FACT_FN(kRowLiftAction, "cargo_lift_sync", nullptr, L"actionOptionIndex", AnyClass);
constexpr int kTagLiftAction = 0x434C4654;  // 'CLFT'

std::atomic<bool> g_watched{false};
std::atomic<int32_t> g_offActionParam{-1};
std::atomic<void*> g_cachedActionFn{nullptr};

using coop::net::CargoLiftIntentPayload;
using coop::net::CargoLiftStatePayload;
using coop::net::ReliableKind;
using coop::net::StringFromWireKey;
using coop::net::WireKeyFromString;
using ue_wrap::FVector;

constexpr uint64_t kMoveStreamMs = 50;  // 20 Hz while moving
constexpr float kEpsZ = 0.5f;

struct TrackedLift {
    std::wstring key;
    ue_wrap::CachedObjRef ref;
    CL::LiftState last{};
    uint64_t lastSendMs = 0;
    bool haveState = false;
    bool mirrorTickOff = false;
    FVector targetLoc{};
    float velZ = 0.f;
    bool targetMoving = false;
    uint8_t targetDir = 0;
};

std::atomic<coop::net::Session*> g_session{nullptr};
std::unordered_map<std::wstring, TrackedLift> g_lifts;
std::unordered_set<void*> g_disabledPuppetCol;
uint64_t g_nextScanMs = 0;

void RestorePuppetCollision(void* puppet) {
    if (g_disabledPuppetCol.erase(puppet) > 0 && puppet && R::IsLive(puppet)) {
        E::SetActorEnableCollision(puppet, true);
    }
}

void RestoreAllPuppetCollision() {
    for (void* p : g_disabledPuppetCol) {
        if (p && R::IsLive(p)) E::SetActorEnableCollision(p, true);
    }
    g_disabledPuppetCol.clear();
}

void RefreshLifts(uint64_t now) {
    if (now < g_nextScanMs && !g_lifts.empty()) return;
    g_nextScanMs = now + 2000;
    const auto found = CL::FindLifts();
    for (void* lift : found) {
        const std::wstring key = CL::KeyOf(lift);
        if (key.empty()) continue;
        auto& entry = g_lifts[key];
        entry.key = key;
        entry.ref.Set(lift);
    }
}

void SendLiftState(coop::net::Session* s, int toSlot, const TrackedLift& tl, const CL::LiftState& st, float velZ) {
    CargoLiftStatePayload p{};
    WireKeyFromString(tl.key, p.liftKey);
    p.platX = st.platLoc.X;
    p.platY = st.platLoc.Y;
    p.platZ = st.platLoc.Z;
    p.velZ = velZ;
    p.moving = st.moving ? 1u : 0u;
    p.direction = st.direction;
    if (toSlot < 0) s->SendReliable(ReliableKind::CargoLiftState, &p, sizeof(p));
    else s->SendReliableToSlot(toSlot, ReliableKind::CargoLiftState, &p, sizeof(p));
}

bool InsideLiftFootprint(const FVector& pos, const FVector& origin, const FVector& extent) {
    return std::fabs(pos.X - origin.X) <= extent.X + 20.f &&
           std::fabs(pos.Y - origin.Y) <= extent.Y + 20.f &&
           pos.Z >= origin.Z - 30.f &&
           pos.Z <= origin.Z + extent.Z + 220.f;
}

void ClaimCargoProps(void* lift, const FVector& origin, const FVector& extent) {
    void* propCls = ue_wrap::object_index::ClassByName(L"prop_C");
    if (!propCls) return;
    struct Ctx { FVector origin; FVector extent; };
    Ctx ctx{origin, extent};
    ue_wrap::object_index::ForEachInstance(propCls, [](void* raw, void* obj, int32_t) {
        if (!obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
        const auto* c = static_cast<const Ctx*>(raw);
        FVector loc{};
        if (!E::TryGetActorLocation(obj, loc)) return;
        if (!InsideLiftFootprint(loc, c->origin, c->extent)) return;
        if (coop::element::Registry::Get().EidForActor(obj) == coop::element::kInvalidId) return;
        coop::prop_drive_host::Claim(obj, "cargo_lift");
    }, &ctx);
    (void)lift;
}

void RebaseRiders(const FVector& origin, const FVector& extent, bool moving, bool isHost) {
    const float topZ = origin.Z + extent.Z;
    std::unordered_set<void*> activeMoving;
    for (int slot = 0; slot < static_cast<int>(coop::net::kMaxPeers); ++slot) {
        coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(static_cast<uint8_t>(slot));
        if (!rp || !rp->valid() || !R::IsLive(rp->GetActor())) continue;
        void* puppet = rp->GetActor();
        FVector pLoc{};
        if (!E::TryGetActorLocation(puppet, pLoc)) continue;
        if (!InsideLiftFootprint(pLoc, origin, extent)) continue;
        if (moving) {
            if (isHost && g_disabledPuppetCol.insert(puppet).second) {
                E::SetActorEnableCollision(puppet, false);
            }
            const float halfH = E::GetActorCharacterHalfHeight(puppet);
            const float targetZ = topZ + (halfH > 10.f ? halfH : 88.f);
            if (std::fabs(pLoc.Z - targetZ) > 1.0f) {
                E::SetActorLocation(puppet, FVector{pLoc.X, pLoc.Y, targetZ});
            }
            activeMoving.insert(puppet);
        }
    }
    if (!isHost && moving) {
        if (void* local = coop::players::Registry::Get().Local(); local && R::IsLive(local)) {
            FVector lLoc{};
            if (E::TryGetActorLocation(local, lLoc) && InsideLiftFootprint(lLoc, origin, extent)) {
                const float halfH = E::GetActorCharacterHalfHeight(local);
                const float targetZ = topZ + (halfH > 10.f ? halfH : 88.f);
                if (lLoc.Z < targetZ - 1.0f || std::fabs(lLoc.Z - targetZ) > 25.0f) {
                    E::SetActorLocation(local, FVector{lLoc.X, lLoc.Y, targetZ});
                }
            }
        }
    }
    if (isHost && !moving) {
        for (auto it = g_disabledPuppetCol.begin(); it != g_disabledPuppetCol.end();) {
            void* p = *it;
            FVector pLoc{};
            if (!p || !R::IsLive(p) || !E::TryGetActorLocation(p, pLoc) || InsideLiftFootprint(pLoc, origin, extent)) {
                if (p && R::IsLive(p)) E::SetActorEnableCollision(p, true);
                it = g_disabledPuppetCol.erase(it);
            } else {
                ++it;
            }
        }
    }
}

SG::Verdict OnLiftActionPre(const SG::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || !s->connected() || s->role() != coop::net::Role::Client) return SG::Verdict::Run;
    if (!c.object || !CL::IsCargoLift(c.object)) return SG::Verdict::Run;
    uint8_t action = 0;
    if (c.locals && c.function) {
        if (g_cachedActionFn.load(std::memory_order_acquire) != c.function) {
            g_offActionParam.store(R::FindParamOffset(c.function, L"action"), std::memory_order_release);
            g_cachedActionFn.store(c.function, std::memory_order_release);
        }
        const int32_t off = g_offActionParam.load(std::memory_order_acquire);
        if (off >= 0) action = *(c.locals + off);
    }
    const std::wstring key = CL::KeyOf(c.object);
    if (key.empty()) return SG::Verdict::Run;
    CargoLiftIntentPayload p{};
    WireKeyFromString(key, p.liftKey);
    p.action = action;
    s->SendReliableToSlot(0, ReliableKind::CargoLiftIntent, &p, sizeof(p));
    UE_LOGI("cargo_lift_sync: CLIENT intercepted action=%u on '%ls' -> CargoLiftIntent",
            static_cast<unsigned>(action), key.c_str());
    return SG::Verdict::Cancel;
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (g_watched.exchange(true, std::memory_order_acq_rel)) return;
    if (!SG::WatchName(kRowLiftAction, kTagLiftAction, &OnLiftActionPre, nullptr)) {
        UE_LOGW("cargo_lift_sync: actionOptionIndex watch refused -- client calls won't route through host");
    }
}

void Tick() {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || !s->connected()) return;
    const uint64_t now = coop::net::NowMs();
    RefreshLifts(now);

    if (s->role() == coop::net::Role::Host) {
        bool anyMoving = false;
        for (auto& kv : g_lifts) {
            TrackedLift& tl = kv.second;
            void* lift = tl.ref.Get();
            if (!lift) continue;
            CL::LiftState st{};
            if (!CL::ReadState(lift, st)) continue;
            const float dt = (tl.lastSendMs > 0 && now > tl.lastSendMs)
                ? static_cast<float>(now - tl.lastSendMs) * 0.001f
                : 0.f;
            const float dz = tl.haveState ? (st.platLoc.Z - tl.last.platLoc.Z) : 0.f;
            const float velZ = (dt > 0.001f) ? (dz / dt) : 0.f;
            const bool moving = st.moving || std::fabs(dz) > kEpsZ;
            st.moving = moving;
            const bool edge = !tl.haveState || moving != tl.last.moving || st.direction != tl.last.direction;
            const bool due = moving && (now - tl.lastSendMs >= kMoveStreamMs);
            if (edge || due) {
                SendLiftState(s, -1, tl, st, velZ);
                tl.last = st;
                tl.lastSendMs = now;
                tl.haveState = true;
            }
            if (moving) {
                anyMoving = true;
                FVector orig{}, ext{};
                if (CL::PlatformBounds(lift, orig, ext)) {
                    ClaimCargoProps(lift, orig, ext);
                    RebaseRiders(orig, ext, true, true);
                }
            }
        }
        if (!anyMoving && !g_disabledPuppetCol.empty()) RestoreAllPuppetCollision();
        return;
    }

    // CLIENT: disable native mirror tick and drive platform to host's position.
    for (auto& kv : g_lifts) {
        TrackedLift& tl = kv.second;
        void* lift = tl.ref.Get();
        if (!lift || !tl.haveState) continue;
        if (!tl.mirrorTickOff) {
            CL::SetActorTickForMirror(lift, false);
            tl.mirrorTickOff = true;
        }
        CL::LiftState cur{};
        const bool haveCur = CL::ReadState(lift, cur);
        const float dx = haveCur ? (tl.targetLoc.X - cur.platLoc.X) : 0.f;
        const float dy = haveCur ? (tl.targetLoc.Y - cur.platLoc.Y) : 0.f;
        const float dz = haveCur ? (tl.targetLoc.Z - cur.platLoc.Z) : 0.f;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (tl.targetMoving) {
            // Smoothly step toward host's target while moving to reduce 20 Hz hitching.
            const FVector next = haveCur && dist < 200.f
                ? FVector{cur.platLoc.X + dx * 0.5f, cur.platLoc.Y + dy * 0.5f, cur.platLoc.Z + dz * 0.5f}
                : tl.targetLoc;
            CL::SetPlatformLocation(lift, next);
        } else if (!haveCur || dist > kEpsZ) {
            CL::SetPlatformLocation(lift, tl.targetLoc);
        }
        FVector orig{}, ext{};
        if (CL::PlatformBounds(lift, orig, ext)) {
            RebaseRiders(orig, ext, tl.targetMoving, false);
        }
    }
}

void OnIntent(const CargoLiftIntentPayload& p, uint8_t senderSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    if (senderSlot == 0 || senderSlot >= coop::net::kMaxPeers) return;
    if (!s->IsSlotWorldReady(senderSlot)) return;
    const std::wstring key = StringFromWireKey(p.liftKey);
    RefreshLifts(coop::net::NowMs());
    auto it = g_lifts.find(key);
    if (it == g_lifts.end()) return;
    void* lift = it->second.ref.Get();
    if (!lift) return;
    CL::LiftState st{};
    if (CL::ReadState(lift, st) && st.moving) return;
    void* caller = nullptr;
    if (coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(senderSlot); rp && rp->valid() && R::IsLive(rp->GetActor())) {
        caller = rp->GetActor();
    } else {
        caller = coop::players::Registry::Get().Local();
    }
    const bool ok = CL::CallAction(lift, caller, p.action);
    UE_LOGI("cargo_lift_sync: HOST action=%u on '%ls' from slot %u ok=%d",
            static_cast<unsigned>(p.action), key.c_str(), static_cast<unsigned>(senderSlot), ok ? 1 : 0);
}

void OnState(const CargoLiftStatePayload& p, uint8_t senderSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Client || senderSlot != 0) return;
    if (!std::isfinite(p.platX) || !std::isfinite(p.platY) || !std::isfinite(p.platZ) || !std::isfinite(p.velZ)) {
        return;
    }
    const std::wstring key = StringFromWireKey(p.liftKey);
    if (key.empty()) return;
    RefreshLifts(coop::net::NowMs());
    TrackedLift& tl = g_lifts[key];
    tl.key = key;
    tl.targetLoc = FVector{p.platX, p.platY, p.platZ};
    tl.velZ = p.velZ;
    tl.targetMoving = p.moving != 0;
    tl.targetDir = p.direction;
    tl.haveState = true;
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    if (peerSlot <= 0 || peerSlot >= static_cast<int>(coop::net::kMaxPeers)) return;
    RefreshLifts(coop::net::NowMs());
    for (auto& kv : g_lifts) {
        TrackedLift& tl = kv.second;
        void* lift = tl.ref.Get();
        if (!lift) continue;
        CL::LiftState st{};
        if (!CL::ReadState(lift, st)) continue;
        SendLiftState(s, peerSlot, tl, st, 0.f);
    }
}

void OnDisconnect() {
    RestoreAllPuppetCollision();
    auto* s = g_session.load(std::memory_order_acquire);
    if (s && s->role() == coop::net::Role::Client) {
        for (auto& kv : g_lifts) {
            if (void* lift = kv.second.ref.Get(); lift && kv.second.mirrorTickOff) {
                CL::SetActorTickForMirror(lift, true);
            }
        }
    }
    g_lifts.clear();
    g_nextScanMs = 0;
}

}  // namespace coop::cargo_lift_sync
