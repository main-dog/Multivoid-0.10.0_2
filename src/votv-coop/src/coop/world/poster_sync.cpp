// coop/world/poster_sync.cpp -- see coop/world/poster_sync.h (RAW-623).

#include "coop/world/poster_sync.h"

#include "coop/net/protocol.h"
#include "coop/net/session.h"

#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/engine/engine.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace coop::poster_sync {
namespace {

namespace R  = ue_wrap::reflection;
namespace GT = ue_wrap::game_thread;
using coop::net::PosterSyncStatePayload;
using coop::net::ReliableKind;
namespace op = coop::net::poster_op;

std::atomic<coop::net::Session*> g_session{nullptr};
int32_t g_offHidden = -1;
uint8_t g_maskHidden = 0;

void* PosterClass() {
    void* cls = ue_wrap::object_index::ClassByName(L"poster_c");
    if (!cls) cls = ue_wrap::object_index::ClassByName(L"poster_C");
    return cls;
}

bool ReadHidden(void* actor) {
    if (!actor) return false;
    if (g_offHidden < 0)
        R::FindBoolProperty(R::ClassOf(actor), L"bHidden", g_offHidden, g_maskHidden);
    if (g_offHidden < 0) return false;
    const uint8_t b = *(reinterpret_cast<const uint8_t*>(actor) + g_offHidden);
    return (b & g_maskHidden) != 0;
}

void WriteHidden(void* actor, bool hidden) {
    if (!actor) return;
    if (g_offHidden < 0)
        R::FindBoolProperty(R::ClassOf(actor), L"bHidden", g_offHidden, g_maskHidden);
    if (g_offHidden < 0) return;
    uint8_t& b = *(reinterpret_cast<uint8_t*>(actor) + g_offHidden);
    b = hidden ? static_cast<uint8_t>(b | g_maskHidden)
               : static_cast<uint8_t>(b & ~g_maskHidden);
}

std::string NarrowName(const std::wstring& w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t ch : w) s.push_back((ch >= 0x20 && ch < 0x7F) ? static_cast<char>(ch) : '_');
    return s;
}

void SendSnapshotTo(coop::net::Session* s, int peerSlot) {
    void* cls = PosterClass();
    if (!cls) return;
    struct SendCtx { coop::net::Session* s; int slot; int sent; } ctx{s, peerSlot, 0};
    ue_wrap::object_index::ForEachInstance(cls, [](void* raw, void* obj, int32_t) {
        auto* c = static_cast<SendCtx*>(raw);
        if (!obj || !R::IsLive(obj)) return;
        const std::string nm = NarrowName(R::ToString(R::NameOf(obj)));
        if (nm.empty()) return;
        ue_wrap::FVector loc{};
        ue_wrap::FRotator rot{};
        if (!ue_wrap::engine::TryGetActorLocation(obj, loc)) return;
        ue_wrap::engine::TryGetActorRotation(obj, rot);
        PosterSyncStatePayload p{};
        p.op = op::kSnapshot;
        p.hidden = ReadHidden(obj) ? 1 : 0;
        std::strncpy(p.name, nm.c_str(), sizeof(p.name) - 1);
        p.x = loc.X; p.y = loc.Y; p.z = loc.Z;
        p.pitch = rot.Pitch; p.yaw = rot.Yaw; p.roll = rot.Roll;
        p.sx = 1.f; p.sy = 1.f; p.sz = 1.f;
        c->s->SendReliableToSlot(c->slot, ReliableKind::PosterSyncState, &p, sizeof(p));
        ++c->sent;
    }, &ctx);
    const int sent = ctx.sent;
    if (sent > 0)
        UE_LOGI("poster_sync: connect-snapshot sent %d poster(s) to slot %d", sent, peerSlot);
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
}

void Tick(coop::net::Session& session) {
    (void)session;
}

void OnPacket(const PosterSyncStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || senderSlot != 0) return;
    char nm[sizeof(p.name) + 1]{};
    std::memcpy(nm, p.name, sizeof(p.name));
    if (nm[0] == '\0') return;
    void* cls = PosterClass();
    if (!cls) return;
    struct FindCtx { const char* nm; void* found; } ctx{nm, nullptr};
    ue_wrap::object_index::ForEachInstance(cls, [](void* raw, void* obj, int32_t) {
        auto* c = static_cast<FindCtx*>(raw);
        if (c->found || !obj || !R::IsLive(obj)) return;
        if (NarrowName(R::ToString(R::NameOf(obj))) == c->nm) c->found = obj;
    }, &ctx);
    void* found = ctx.found;
    if (!found) return;
    if (p.op == op::kSnapshot) {
        WriteHidden(found, p.hidden != 0);
        // B17.1 (RAW-059): also align poster transform when host moved the wall map/poster.
        if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
            std::isfinite(p.pitch) && std::isfinite(p.yaw) && std::isfinite(p.roll)) {
            ue_wrap::FVector cur{};
            if (ue_wrap::engine::TryGetActorLocation(found, cur)) {
                const float dx = cur.X - p.x, dy = cur.Y - p.y, dz = cur.Z - p.z;
                if (dx * dx + dy * dy + dz * dz > 4.0f) {
                    ue_wrap::engine::SetActorLocation(found, ue_wrap::FVector{p.x, p.y, p.z});
                    ue_wrap::engine::SetActorRotation(found, ue_wrap::FRotator{p.pitch, p.yaw, p.roll});
                }
            }
        }
        UE_LOGI("poster_sync: CLIENT aligned poster '%s' hidden=%u", nm, static_cast<unsigned>(p.hidden));
    }
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    SendSnapshotTo(s, peerSlot);
}

void OnWorldChange() {}

void OnDisconnect() {
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::poster_sync
