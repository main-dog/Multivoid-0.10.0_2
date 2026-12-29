// coop/props/fireext_thrust_sync.cpp -- see coop/props/fireext_thrust_sync.h.

#include "coop/props/fireext_thrust_sync.h"

#include "coop/element/element.h"
#include "coop/element/registry.h"
#include "coop/net/net_clock.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/props/prop_drive_host.h"
#include "coop/props/prop_verb_policy.h"
#include "coop/props/prop_verb_sync.h"
#include "coop/world/spawn_authority.h"

#include "ue_wrap/actors/fire_extinguisher.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace coop::fireext_thrust_sync {
namespace {

namespace FX = ue_wrap::fire_extinguisher;
namespace R  = ue_wrap::reflection;
namespace SG = ue_wrap::script_gate;
namespace P  = coop::prop_verb_policy;

UE_FACT_FN(kRowShoot, "fireext_thrust_sync", L"prop_fireExt_C", L"shoot", Declared);

constexpr int      kTagShoot = 0x46585400;  // 'FXT'
constexpr size_t   kMaxHeld = 16;
constexpr uint64_t kPollIntervalMs = 250;
constexpr float    kChargeEps = 0.005f;

std::atomic<coop::net::Session*> g_session{nullptr};
bool     g_watched = false;
uint64_t g_refused = 0;
uint64_t g_lastPollMs = 0;

struct Held {
    void*   actor;
    int32_t idx;
};
std::vector<Held> g_held;  // the host's extinguishers in runaway thrust

struct ExtState {
    float charge = 1.0f;
    bool  spraying = false;
};
std::unordered_map<uint32_t, ExtState> g_extStates;
std::unordered_map<uint32_t, ExtState> g_pendingClient;

// A client's copy starts no runaway of its own.
SG::Verdict OnShootPre(const SG::Call& call) {
    if (!coop::spawn_authority::IsActiveClientSession()) return SG::Verdict::Run;
    const uint64_t n = ++g_refused;
    if ((n & (n - 1)) == 0)
        UE_LOGI("fireext_thrust: a client copy's runaway thrust refused on %p (call #%llu)", call.object,
                static_cast<unsigned long long>(n));
    return SG::Verdict::Cancel;
}

// The host's extinguisher went off: it is held for the stream from the next tick.
void OnShootPost(const SG::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host || !call.object) return;
    for (const Held& h : g_held)
        if (h.actor == call.object) return;
    if (g_held.size() >= kMaxHeld) return;
    g_held.push_back({call.object, R::InternalIndexOf(call.object)});
    UE_LOGI("fireext_thrust: the host's extinguisher %p went off -- streamed while it thrusts", call.object);
}

void FlushPendingClient() {
    for (auto it = g_pendingClient.begin(); it != g_pendingClient.end();) {
        auto* el = coop::element::Registry::Get().Get(it->first);
        void* actor = el ? el->GetActor() : nullptr;
        if (actor && R::IsLive(actor) && FX::IsExtinguisher(actor)) {
            FX::WriteCharge(actor, it->second.charge);
            FX::WriteSpraying(actor, it->second.spraying);
            g_extStates[it->first] = it->second;
            it = g_pendingClient.erase(it);
        } else {
            ++it;
        }
    }
}

void PollHostChargeAndSpray(coop::net::Session* s) {
    const uint64_t now = coop::net::NowMs();
    if (now - g_lastPollMs < kPollIntervalMs) return;
    g_lastPollMs = now;
    if (!FX::ResolveNames()) return;

    std::vector<void*> exts;
    ue_wrap::object_index::InstancesWhere(
        [](void* cls, void*) {
            if (!cls) return false;
            void* base = R::FindClass(L"prop_fireExt_C");
            if (base) return (cls == base) || R::IsDescendantOfAny(cls, &base, 1);
            for (void* c = cls; c; c = R::SuperStructOf(c)) {
                if (R::NameEquals(R::NameOf(c), L"prop_fireExt_C")) return true;
            }
            return false;
        },
        nullptr,
        exts);

    for (void* ext : exts) {
        if (!ext || R::NameStartsWith(R::NameOf(ext), L"Default__") || !R::IsLive(ext) || !FX::IsExtinguisher(ext))
            continue;
        const auto eid = coop::element::Registry::Get().EidForActor(ext);
        if (eid == coop::element::kInvalidId) continue;
        float charge = 0.0f;
        bool spraying = false;
        if (!FX::ReadCharge(ext, charge)) continue;
        FX::ReadSpraying(ext, spraying);
        if (!std::isfinite(charge)) continue;
        if (charge < 0.0f) charge = 0.0f;
        if (charge > 1.0f) charge = 1.0f;

        auto& prev = g_extStates[static_cast<uint32_t>(eid)];
        if (std::fabs(prev.charge - charge) < kChargeEps && prev.spraying == spraying) continue;
        prev.charge = charge;
        prev.spraying = spraying;
        coop::prop_verb_sync::HostCommitState(static_cast<uint32_t>(eid), 0,
                                              coop::net::PropVerbKind::FireExtState, 0,
                                              charge, 0.0f, spraying ? 1u : 0u,
                                              "prop_fireExt_C", nullptr);
    }
    (void)s;
}

}  // namespace

void Install(coop::net::Session* s) {
    g_session.store(s, std::memory_order_release);
    if (g_watched) return;
    g_watched = true;
    if (SG::WatchName(kRowShoot, kTagShoot, &OnShootPre, &OnShootPost))
        UE_LOGI("fireext_thrust: prop_fireExt_C::shoot is watched (refused on a client's copy, streamed from the host's)");
    else
        UE_LOGE("fireext_thrust: the watch on prop_fireExt_C::shoot was refused -- each peer's copy thrusts on its own");
}

void Tick(coop::net::Session* s) {
    if (!s || !s->connected()) return;
    if (s->role() == coop::net::Role::Client) {
        if (!g_pendingClient.empty()) FlushPendingClient();
        return;
    }

    PollHostChargeAndSpray(s);

    if (g_held.empty()) return;
    for (size_t i = 0; i < g_held.size();) {
        const Held h = g_held[i];
        bool thrusting = false;
        float charge = 0.f;
        const bool live = R::IsLiveByIndex(h.actor, h.idx);
        if (live && FX::ReadThrusting(h.actor, thrusting) && thrusting && FX::ReadCharge(h.actor, charge) && charge > 0.f) {
            coop::prop_drive_host::Claim(h.actor, "extinguisher thrust");
            ++i;
            continue;
        }
        if (live) {
            coop::prop_drive_host::Release(h.actor);
            UE_LOGI("fireext_thrust: the host's extinguisher %p is spent -- it coasts to rest", h.actor);
        }
        g_held[i] = g_held.back();
        g_held.pop_back();
    }
}

void OnClientVerbState(uint32_t eid, float charge, bool spraying) {
    if (!std::isfinite(charge) || charge < 0.0f || charge > 1.0f) return;
    auto it = g_extStates.find(eid);
    float accepted = charge;
    if (it != g_extStates.end()) {
        if (!P::ClampMonotonicDrain(it->second.charge, charge, 0.0f, 1.0f, accepted)) {
            return;
        }
    }
    auto* el = coop::element::Registry::Get().Get(eid);
    void* actor = el ? el->GetActor() : nullptr;
    if (actor && R::IsLive(actor) && FX::IsExtinguisher(actor)) {
        FX::WriteCharge(actor, accepted);
        FX::WriteSpraying(actor, spraying);
        g_extStates[eid] = ExtState{accepted, spraying};
    } else {
        g_pendingClient[eid] = ExtState{accepted, spraying};
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    for (const auto& kv : g_extStates) {
        coop::net::PropVerbStatePayload st{};
        st.eid = kv.first;
        st.actorSlot = 0;
        st.verb = static_cast<uint8_t>(coop::net::PropVerbKind::FireExtState);
        st.status = static_cast<uint8_t>(coop::net::PropVerbStatus::Accepted);
        st.value = kv.second.charge;
        st.flags = kv.second.spraying ? 1u : 0u;
        const char cls[] = "prop_fireExt_C";
        st.classLen = static_cast<uint8_t>(sizeof(cls) - 1);
        std::memcpy(st.className, cls, st.classLen);
        s->SendReliableToSlot(slot, coop::net::ReliableKind::PropVerbState, &st, sizeof(st));
    }
}

void OnDisconnect() {
    if (g_refused > 0)
        UE_LOGI("fireext_thrust: %llu runaway starts refused on this client's copies over the session",
                static_cast<unsigned long long>(g_refused));
    g_refused = 0;
    g_held.clear();
    g_extStates.clear();
    g_pendingClient.clear();
    g_lastPollMs = 0;
}

}  // namespace coop::fireext_thrust_sync
