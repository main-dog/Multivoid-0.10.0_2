// coop/interactables/laptop_parts_sync.cpp -- base PC 5 cabled parts (RAW-153).
#include "coop/interactables/laptop_parts_sync.h"

#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/devices/laptop.h"
#include "ue_wrap/engine/engine.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>

namespace coop::laptop_parts_sync {
namespace {

namespace R  = ue_wrap::reflection;
namespace GT = ue_wrap::game_thread;

// Note double 'r' in pcpart_speakerr (verified in 0.10.0_2 capture).
const wchar_t* const kPartFields[5] = {
    L"pcpart_block",
    L"pcpart_keyboard",
    L"pcpart_mouse",
    L"pcpart_speakerr",
    L"pcpart_zip",
};

std::atomic<coop::net::Session*> g_session{nullptr};
int32_t g_offPart[5] = {-1, -1, -1, -1, -1};
int32_t g_offChildActor = -1;
bool g_haveLast = false;
coop::net::LaptopPartsStatePayload g_last{};
std::chrono::steady_clock::time_point g_nextPoll{};

void* ResolvePart(void* laptop, int idx) {
    if (!laptop || idx < 0 || idx >= 5) return nullptr;
    if (g_offPart[idx] < 0)
        g_offPart[idx] = R::FindPropertyOffset(R::ClassOf(laptop), kPartFields[idx]);
    if (g_offPart[idx] < 0) return nullptr;
    void* comp = *reinterpret_cast<void**>(static_cast<uint8_t*>(laptop) + g_offPart[idx]);
    if (!comp || !R::IsLive(comp)) return nullptr;
    if (g_offChildActor < 0)
        g_offChildActor = R::FindPropertyOffset(R::ClassOf(comp), L"ChildActor");
    if (g_offChildActor < 0) return nullptr;
    void* actor = *reinterpret_cast<void**>(static_cast<uint8_t*>(comp) + g_offChildActor);
    return (actor && R::IsLive(actor)) ? actor : nullptr;
}

bool ReadAll(coop::net::LaptopPartsStatePayload& out) {
    void* laptop = ue_wrap::laptop::EnsureResolved() ? ue_wrap::laptop::Instance() : nullptr;
    if (!laptop) return false;
    bool any = false;
    for (int i = 0; i < 5; ++i) {
        void* a = ResolvePart(laptop, i);
        if (!a) continue;
        ue_wrap::FVector loc{};
        ue_wrap::FRotator rot{};
        if (!ue_wrap::engine::TryGetActorLocation(a, loc)) continue;
        ue_wrap::engine::TryGetActorRotation(a, rot);
        out.parts[i] = {loc.X, loc.Y, loc.Z, rot.Pitch, rot.Yaw, rot.Roll};
        any = true;
    }
    return any;
}

bool Moved(const coop::net::LaptopPartsStatePayload& a, const coop::net::LaptopPartsStatePayload& b) {
    for (int i = 0; i < 5; ++i) {
        if (std::fabs(a.parts[i].x - b.parts[i].x) > 1.5f ||
            std::fabs(a.parts[i].y - b.parts[i].y) > 1.5f ||
            std::fabs(a.parts[i].z - b.parts[i].z) > 1.5f)
            return true;
    }
    return false;
}

}  // namespace

void Install(coop::net::Session* session) { g_session.store(session, std::memory_order_release); }

void Tick(coop::net::Session& session) {
    if (!GT::IsGameThread() || !session.connected() || session.role() != coop::net::Role::Host) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < g_nextPoll) return;
    g_nextPoll = now + std::chrono::milliseconds(500);
    coop::net::LaptopPartsStatePayload cur{};
    if (!ReadAll(cur)) return;
    if (!g_haveLast || Moved(cur, g_last)) {
        g_last = cur;
        g_haveLast = true;
        session.SendReliable(coop::net::ReliableKind::LaptopPartsState, &cur, sizeof(cur));
    }
}

void OnState(const coop::net::LaptopPartsStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || senderSlot != 0) return;
    void* laptop = ue_wrap::laptop::EnsureResolved() ? ue_wrap::laptop::Instance() : nullptr;
    if (!laptop) return;
    for (int i = 0; i < 5; ++i) {
        void* a = ResolvePart(laptop, i);
        if (!a) continue;
        const auto& pp = p.parts[i];
        if (!std::isfinite(pp.x) || !std::isfinite(pp.y) || !std::isfinite(pp.z)) continue;
        ue_wrap::engine::SetActorLocation(a, ue_wrap::FVector{pp.x, pp.y, pp.z});
    }
}

void OnIntent(coop::net::Session& session, const coop::net::LaptopPartsIntentPayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || session.role() != coop::net::Role::Host || senderSlot < 1) return;
    if (p.partIndex >= 5) return;
    void* laptop = ue_wrap::laptop::EnsureResolved() ? ue_wrap::laptop::Instance() : nullptr;
    void* a = ResolvePart(laptop, p.partIndex);
    if (!a) return;
    if (!std::isfinite(p.pose.x) || !std::isfinite(p.pose.y) || !std::isfinite(p.pose.z)) return;
    ue_wrap::engine::SetActorLocation(a, ue_wrap::FVector{p.pose.x, p.pose.y, p.pose.z});
    g_nextPoll = {};
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    coop::net::LaptopPartsStatePayload cur{};
    if (ReadAll(cur))
        s->SendReliableToSlot(peerSlot, coop::net::ReliableKind::LaptopPartsState, &cur, sizeof(cur));
}

void OnDisconnect() {
    g_haveLast = false;
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::laptop_parts_sync
