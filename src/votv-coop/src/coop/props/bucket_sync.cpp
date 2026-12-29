// coop/props/bucket_sync.cpp -- see coop/props/bucket_sync.h.

#include "coop/props/bucket_sync.h"

#include "coop/element/element.h"
#include "coop/element/registry.h"
#include "coop/net/net_clock.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/props/prop_verb_policy.h"
#include "coop/props/prop_verb_sync.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/engine/world_identity.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace coop::bucket_sync {
namespace {

namespace R = ue_wrap::reflection;
namespace P = coop::prop_verb_policy;

constexpr uint64_t kPollIntervalMs = 250;
constexpr float kEps = 0.05f;

struct BucketOffsets {
    bool isBucket = false;
    int32_t waterOff = -1;
    int32_t concreteOff = -1;
};

struct BucketSnap {
    float water = 0.0f;
    float concrete = 0.0f;
    uint64_t lastEchoSuppressMs = 0;
};

std::atomic<coop::net::Session*> g_session{nullptr};
uint32_t g_worldGen = 0;
uint64_t g_lastPollMs = 0;
std::unordered_map<void*, BucketOffsets> g_classCache;
std::unordered_map<uint32_t, BucketSnap> g_lastByEid;
std::unordered_map<uint32_t, BucketSnap> g_pendingClient;
void* g_baseBucketClass = nullptr;
Stats g_stats;

void SyncWorld() {
    ue_wrap::world_identity::CurrentWorld();
    const uint32_t gen = ue_wrap::world_identity::Generation();
    if (gen == g_worldGen) return;
    g_worldGen = gen;
    g_baseBucketClass = nullptr;
    g_classCache.clear();
    g_lastByEid.clear();
    g_pendingClient.clear();
}

void* EnsureBaseBucketClass() {
    if (!g_baseBucketClass) {
        g_baseBucketClass = R::FindClass(L"prop_bucket_C");
    }
    return g_baseBucketClass;
}

BucketOffsets ResolveOffsets(void* cls) {
    if (!cls) return {};
    auto it = g_classCache.find(cls);
    if (it != g_classCache.end()) return it->second;

    BucketOffsets off{};
    void* base = EnsureBaseBucketClass();
    if (base) {
        off.isBucket = (cls == base) || R::IsDescendantOfAny(cls, &base, 1);
    } else {
        for (void* c = cls; c; c = R::SuperStructOf(c)) {
            if (R::NameEquals(R::NameOf(c), L"prop_bucket_C")) {
                off.isBucket = true;
                break;
            }
        }
    }
    if (off.isBucket) {
        off.waterOff = R::FindPropertyOffset(cls, L"water");
        if (off.waterOff < 0) off.waterOff = R::FindPropertyOffset(cls, L"waterLevel");
        off.concreteOff = R::FindPropertyOffset(cls, L"concrete");
        if (off.concreteOff < 0) off.concreteOff = R::FindPropertyOffset(cls, L"cement");
    }
    g_classCache.emplace(cls, off);
    return off;
}

void ApplyToActor(void* actor, float water, float concrete) {
    if (!actor || !R::IsLive(actor)) return;
    const BucketOffsets off = ResolveOffsets(R::ClassOf(actor));
    if (!off.isBucket) return;
    auto* base = static_cast<uint8_t*>(actor);
    if (off.waterOff >= 0) {
        *reinterpret_cast<float*>(base + off.waterOff) = water;
    }
    if (off.concreteOff >= 0) {
        *reinterpret_cast<float*>(base + off.concreteOff) = concrete;
    }
}

void FlushPendingClient() {
    for (auto it = g_pendingClient.begin(); it != g_pendingClient.end();) {
        auto* el = coop::element::Registry::Get().Get(it->first);
        void* actor = el ? el->GetActor() : nullptr;
        if (actor && R::IsLive(actor)) {
            ApplyToActor(actor, it->second.water, it->second.concrete);
            g_lastByEid[it->first] = it->second;
            ++g_stats.statesApplied;
            it = g_pendingClient.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace

void Install(coop::net::Session* s) {
    g_session.store(s, std::memory_order_release);
}

bool IsBucketActor(void* actor) {
    if (!actor) return false;
    return ResolveOffsets(R::ClassOf(actor)).isBucket;
}

bool HostReadBucket(void* actor, float& outWater, float& outConcrete) {
    outWater = 0.0f;
    outConcrete = 0.0f;
    if (!actor || !R::IsLive(actor)) return false;
    const BucketOffsets off = ResolveOffsets(R::ClassOf(actor));
    if (!off.isBucket) return false;
    const auto* base = static_cast<const uint8_t*>(actor);
    if (off.waterOff >= 0) outWater = *reinterpret_cast<const float*>(base + off.waterOff);
    if (off.concreteOff >= 0) outConcrete = *reinterpret_cast<const float*>(base + off.concreteOff);
    return (off.waterOff >= 0 || off.concreteOff >= 0);
}

bool HostWriteBucket(void* actor, float water, float concrete) {
    float cw = 0.0f, cc = 0.0f;
    if (!P::ClampFluidLevel(water, P::kMaxFluidLevel, cw) ||
        !P::ClampFluidLevel(concrete, P::kMaxFluidLevel, cc)) {
        return false;
    }
    if (!actor || !R::IsLive(actor) || !IsBucketActor(actor)) return false;
    ApplyToActor(actor, cw, cc);
    return true;
}

void Tick(coop::net::Session* s) {
    SyncWorld();
    if (!s || !s->connected()) return;

    if (s->role() == coop::net::Role::Client) {
        if (!g_pendingClient.empty()) FlushPendingClient();
        return;
    }

    const uint64_t now = coop::net::NowMs();
    if (now - g_lastPollMs < kPollIntervalMs) return;
    g_lastPollMs = now;
    ++g_stats.polls;

    std::vector<void*> buckets;
    ue_wrap::object_index::InstancesWhere(
        [](void* cls, void*) {
            return cls && ResolveOffsets(cls).isBucket;
        },
        nullptr,
        buckets);

    for (void* b : buckets) {
        if (!b || R::NameStartsWith(R::NameOf(b), L"Default__") || !R::IsLive(b)) continue;
        const auto eid = coop::element::Registry::Get().EidForActor(b);
        if (eid == coop::element::kInvalidId) continue;
        float w = 0.0f, c = 0.0f;
        if (!HostReadBucket(b, w, c)) continue;
        float cw = 0.0f, cc = 0.0f;
        if (!P::ClampFluidLevel(w, P::kMaxFluidLevel, cw)) cw = 0.0f;
        if (!P::ClampFluidLevel(c, P::kMaxFluidLevel, cc)) cc = 0.0f;

        auto& prev = g_lastByEid[static_cast<uint32_t>(eid)];
        if (std::fabs(prev.water - cw) < kEps && std::fabs(prev.concrete - cc) < kEps) continue;
        prev.water = cw;
        prev.concrete = cc;
        prev.lastEchoSuppressMs = now;
        const std::wstring clsW = R::ClassNameOf(b);
        std::string clsA;
        clsA.reserve(clsW.size());
        for (wchar_t ch : clsW) clsA.push_back((ch >= 0 && ch < 128) ? static_cast<char>(ch) : '?');
        coop::prop_verb_sync::HostCommitState(static_cast<uint32_t>(eid), 0,
                                              coop::net::PropVerbKind::BucketEdit, 0,
                                              cw, cc, 0, clsA.c_str(), nullptr);
        ++g_stats.statesSent;
    }
}

void OnClientVerbState(uint32_t eid, float water, float concrete, uint8_t /*flags*/) {
    float cw = 0.0f, cc = 0.0f;
    if (!P::ClampFluidLevel(water, P::kMaxFluidLevel, cw) ||
        !P::ClampFluidLevel(concrete, P::kMaxFluidLevel, cc)) {
        return;
    }
    ++g_stats.statesReceived;
    auto* el = coop::element::Registry::Get().Get(eid);
    void* actor = el ? el->GetActor() : nullptr;
    if (actor && R::IsLive(actor)) {
        ApplyToActor(actor, cw, cc);
        g_lastByEid[eid] = BucketSnap{cw, cc, coop::net::NowMs()};
        ++g_stats.statesApplied;
    } else {
        g_pendingClient[eid] = BucketSnap{cw, cc, coop::net::NowMs()};
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    for (const auto& kv : g_lastByEid) {
        coop::net::PropVerbStatePayload st{};
        st.eid = kv.first;
        st.actorSlot = 0;
        st.verb = static_cast<uint8_t>(coop::net::PropVerbKind::BucketEdit);
        st.status = static_cast<uint8_t>(coop::net::PropVerbStatus::Accepted);
        st.value = kv.second.water;
        st.value2 = kv.second.concrete;
        const char cls[] = "prop_bucket_C";
        st.classLen = static_cast<uint8_t>(sizeof(cls) - 1);
        std::memcpy(st.className, cls, st.classLen);
        s->SendReliableToSlot(slot, coop::net::ReliableKind::PropVerbState, &st, sizeof(st));
    }
}

void OnDisconnect() {
    UE_LOGI("bucket_sync: session end -- polls=%llu sent=%llu applied=%llu tracked=%zu",
            static_cast<unsigned long long>(g_stats.polls),
            static_cast<unsigned long long>(g_stats.statesSent),
            static_cast<unsigned long long>(g_stats.statesApplied),
            g_lastByEid.size());
    g_lastByEid.clear();
    g_pendingClient.clear();
    g_lastPollMs = 0;
    g_stats = Stats{};
}

Stats DebugStats() {
    Stats out = g_stats;
    out.tracked = g_lastByEid.size();
    out.pending = g_pendingClient.size();
    return out;
}

}  // namespace coop::bucket_sync
