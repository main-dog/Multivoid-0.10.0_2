// coop/world/world_speed_sync.cpp -- host-authored global world time dilation (time clock, RAW-137).

#include "coop/world/world_speed_sync.h"

#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/sleep_sync.h"

#include "ue_wrap/actors/sleep.h"
#include "ue_wrap/core/log.h"

#include <atomic>
#include <cmath>
#include <cstdint>

namespace coop::world_speed_sync {
namespace {

namespace SLP = ue_wrap::sleep;

constexpr float kMinDilation = 0.05f;
constexpr float kMaxDilation = 100.0f;
constexpr float kEps = 0.01f;

std::atomic<coop::net::Session*> g_session{nullptr};
float g_lastSent = 1.0f;
float g_targetDilation = 1.0f;

float ClampDilation(float v) {
    if (!std::isfinite(v)) return 1.0f;
    if (v < kMinDilation) return kMinDilation;
    if (v > kMaxDilation) return kMaxDilation;
    return v;
}

void SendTo(coop::net::Session* s, int toSlot, float dilation) {
    coop::net::WorldSpeedPayload p{};
    p.dilation = dilation;
    p.active = std::fabs(dilation - 1.0f) > kEps ? 1u : 0u;
    if (toSlot < 0)
        s->SendReliable(coop::net::ReliableKind::WorldSpeed, &p, sizeof(p));
    else
        s->SendReliableToSlot(toSlot, coop::net::ReliableKind::WorldSpeed, &p, sizeof(p));
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
}

void Tick() {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || !s->connected()) return;
    if (s->role() != coop::net::Role::Host) return;
    if (!SLP::EnsureResolved()) return;
    // Exclude host's own sleep speed-up (that is managed by sleep_sync / sleep_rest).
    if (SLP::IsSleeping()) return;
    const float cur = SLP::GetGlobalTimeDilation();
    if (cur <= 0.f || !std::isfinite(cur)) return;
    const float clamped = ClampDilation(cur);
    if (std::fabs(clamped - g_lastSent) > kEps) {
        const float prev = g_lastSent;
        g_lastSent = clamped;
        g_targetDilation = clamped;
        SendTo(s, -1, clamped);
        UE_LOGI("world_speed_sync: HOST dilation %.3f -> %.3f", prev, clamped);
    }
}

void OnReliable(const coop::net::WorldSpeedPayload& p, uint8_t senderSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() == coop::net::Role::Host) return;
    if (senderSlot != 0) return;
    if (!std::isfinite(p.dilation) || p.dilation < kMinDilation || p.dilation > kMaxDilation) {
        UE_LOGW("world_speed_sync: refused out-of-range dilation %.3f", p.dilation);
        return;
    }
    g_targetDilation = p.dilation;
    if (SLP::EnsureResolved()) {
        SLP::SetGlobalTimeDilation(g_targetDilation);
    }
    UE_LOGI("world_speed_sync: CLIENT applied dilation %.3f (active=%u)",
            g_targetDilation, static_cast<unsigned>(p.active));
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    if (peerSlot <= 0 || peerSlot >= static_cast<int>(coop::net::kMaxPeers)) return;
    if (std::fabs(g_lastSent - 1.0f) > kEps) {
        SendTo(s, peerSlot, g_lastSent);
    }
}

void OnDisconnect() {
    auto* s = g_session.load(std::memory_order_acquire);
    if (s && s->role() != coop::net::Role::Host && std::fabs(g_targetDilation - 1.0f) > kEps) {
        if (SLP::EnsureResolved()) SLP::SetGlobalTimeDilation(1.0f);
    }
    g_lastSent = 1.0f;
    g_targetDilation = 1.0f;
}

float TargetWorldDilation() {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || s->role() == coop::net::Role::Host) return 1.0f;
    return g_targetDilation;
}

}  // namespace coop::world_speed_sync
