// coop/player/nightmare_roll.cpp -- per-player nightmare roll while resting at dilation 1.
// Each peer rolls independently every 25s real time (~500 game seconds / 20x) and triggers
// only its own local dream/nightmare without waking any other sleeping player. RAW-394 / RAW-601.

#include "coop/player/nightmare_roll.h"

#include "coop/net/net_clock.h"
#include "coop/net/session.h"
#include "coop/player/sleep_rest.h"

#include "ue_wrap/actors/sleep.h"
#include "ue_wrap/actors/vitals.h"
#include "ue_wrap/core/log.h"

#include <atomic>
#include <cstdlib>

namespace coop::nightmare_roll {
namespace {

namespace SLP = ue_wrap::sleep;
namespace V = ue_wrap::vitals;

constexpr uint64_t kRollIntervalMs = 25000;  // 500 game-seconds / 20x sleep factor

std::atomic<coop::net::Session*> g_session{nullptr};
uint64_t g_restAccumMs = 0;
uint64_t g_lastTickMs = 0;
bool g_wasResting = false;
bool g_triggeredThisRest = false;
uint32_t g_triggeredCount = 0;

bool IsDreaming() {
    float dreaming = 0.f;
    return V::Read(V::Field::Dreaming, &dreaming) && dreaming != 0.f;
}

bool FireLocalNightmare() {
    auto* s = g_session.load(std::memory_order_acquire);
    const char* role = (s && s->role() == coop::net::Role::Host) ? "host" : "client";
    const std::wstring bed = SLP::BedClassName();
    if (!SLP::TriggerLocalNightmare()) {
        UE_LOGW("nightmare_roll: local dream trigger did not run (role=%s, bed='%ls')", role, bed.c_str());
        return false;
    }
    g_triggeredThisRest = true;
    ++g_triggeredCount;
    UE_LOGI("nightmare_roll: local dream triggered (role=%s, bed='%ls', count=%u)",
            role, bed.c_str(), g_triggeredCount);
    return true;
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
}

void Tick() {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || !s->connected()) return;
    const uint64_t now = coop::net::NowMs();
    const bool resting = coop::sleep_rest::IsResting() && !IsDreaming();
    if (!resting) {
        g_wasResting = false;
        g_restAccumMs = 0;
        g_lastTickMs = 0;
        g_triggeredThisRest = false;
        return;
    }
    if (!g_wasResting) {
        g_wasResting = true;
        g_restAccumMs = 0;
        g_lastTickMs = now;
        g_triggeredThisRest = false;
        return;
    }
    if (g_lastTickMs != 0 && now > g_lastTickMs) {
        const uint64_t dt = now - g_lastTickMs;
        if (dt < 5000) g_restAccumMs += dt;
    }
    g_lastTickMs = now;
    if (g_triggeredThisRest || g_restAccumMs < kRollIntervalMs) return;
    g_restAccumMs = 0;

    float prob = 0.05f;
    SLP::ReadBedDreamProb(prob);
    if (prob <= 0.f) return;
    if (prob >= 1.f) {
        FireLocalNightmare();
        return;
    }
    const float roll = static_cast<float>(std::rand() % 10000) / 10000.f;
    if (roll < prob) {
        FireLocalNightmare();
    }
}

bool TriggerForDrill() {
    if (!SLP::IsSleeping() && !coop::sleep_rest::IsResting()) return false;
    return FireLocalNightmare();
}

uint32_t TriggeredCount() { return g_triggeredCount; }

void OnDisconnect() {
    g_restAccumMs = 0;
    g_lastTickMs = 0;
    g_wasResting = false;
    g_triggeredThisRest = false;
    g_triggeredCount = 0;
}

}  // namespace coop::nightmare_roll
