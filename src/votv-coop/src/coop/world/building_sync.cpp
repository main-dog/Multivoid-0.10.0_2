// coop/world/building_sync.cpp -- see coop/world/building_sync.h.

#include "coop/world/building_sync.h"

#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/world/building_policy.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/facts/function_row.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

namespace coop::building_sync {
namespace {

namespace E  = ue_wrap::engine;
namespace P  = coop::building_policy;
namespace SG = ue_wrap::script_gate;

// Existing AnyClass row from fingerprints_0.10.0_2.inc (no synthetic rows).
UE_FACT_FN(kRowWallFixerFix, "building_sync", nullptr, L"wallFixer_fix", AnyClass);
constexpr int kTagWallFixer = 0x424C4401;  // 'BLD1'

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
bool g_settled = false;
uint32_t g_nextReqId = 1;

P::BuildDedupWindow g_dedup;
P::BuildLedger g_ledger;
Stats g_stats;
uint32_t g_worldGen = 0;

std::string ClampStr(const char* src, size_t len, size_t cap) {
    if (!src) return {};
    return std::string(src, std::min(len, cap));
}

void CopyWire(char* dst, size_t cap, uint8_t& outLen, const std::string& src) {
    std::memset(dst, 0, cap);
    const size_t n = std::min(src.size(), cap);
    if (n > 0) std::memcpy(dst, src.data(), n);
    outLen = static_cast<uint8_t>(n);
}

void Broadcast(coop::net::Session* s, const coop::net::BuildingStatePayload& st, int targetSlot = -1) {
    if (!s || !s->connected()) return;
    if (targetSlot >= 0) {
        s->SendReliableToSlot(targetSlot, coop::net::ReliableKind::BuildingState, &st, sizeof(st));
        return;
    }
    for (int slot = 1; slot < static_cast<int>(coop::net::kMaxPeers); ++slot) {
        if (!s->IsSlotWorldReady(slot)) continue;
        s->SendReliableToSlot(slot, coop::net::ReliableKind::BuildingState, &st, sizeof(st));
    }
}

SG::Verdict OnWallFixerPre(const SG::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || !call.object)
        return SG::Verdict::Run;
    // Allow client-local trowel repair to request host validation in future hook expansion;
    // observe-only here so base trowel/grime repair keeps working undisturbed.
    return SG::Verdict::Run;
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    ue_wrap::world_identity::CurrentWorld();
    g_worldGen = ue_wrap::world_identity::Generation();
    if (g_watched) return;
    g_watched = true;
    const bool ok = SG::WatchName(kRowWallFixerFix, kTagWallFixer, &OnWallFixerPre, nullptr);
    UE_LOGI("building_sync: wallFixer_fix watch registered ok=%d", ok ? 1 : 0);
}

void Tick() {
    if (g_settled || !g_watched) return;
    SG::ResolvePendingNames();
    if (SG::NameWatchSettled(kRowWallFixerFix, kTagWallFixer)) {
        g_settled = true;
        UE_LOGI("building_sync: watch settled live=%d", SG::NameWatchLive(kRowWallFixerFix, kTagWallFixer) ? 1 : 0);
    }
}

void OnDisconnect() {
    UE_LOGI("building_sync: session end -- sent=%llu accepted=%llu refused=%llu applied=%llu replay=%llu ledger=%zu",
            static_cast<unsigned long long>(g_stats.intentsSent),
            static_cast<unsigned long long>(g_stats.intentsAccepted),
            static_cast<unsigned long long>(g_stats.intentsRefused),
            static_cast<unsigned long long>(g_stats.statesApplied),
            static_cast<unsigned long long>(g_stats.replaySent),
            g_ledger.Size());
    g_dedup.Clear();
    ue_wrap::world_identity::CurrentWorld();
    const uint32_t gen = ue_wrap::world_identity::Generation();
    auto* s = g_session.load(std::memory_order_acquire);
    const bool keepHostWorld = (s && s->role() == coop::net::Role::Host && gen == g_worldGen);
    g_worldGen = gen;
    if (!keepHostWorld) {
        g_ledger.Clear();
        g_stats = Stats{};
        g_nextReqId = 1;
    }
}

void OnPeerGone(uint8_t slot) {
    g_dedup.ClearSlot(slot);
}

uint32_t ClientSendIntent(uint32_t pieceId, P::BuildOp op,
                          float x, float y, float z, float pitch, float yaw, float roll,
                          float matCost, uint8_t flags, const char* className) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client) return 0;
    coop::net::BuildingIntentPayload p{};
    p.reqId = g_nextReqId++;
    if (g_nextReqId == 0) g_nextReqId = 1;
    p.pieceId = pieceId;
    p.op = static_cast<uint8_t>(op);
    p.x = x; p.y = y; p.z = z;
    p.pitch = pitch; p.yaw = yaw; p.roll = roll;
    p.matCost = matCost;
    p.flags = flags;
    if (className) CopyWire(p.className, sizeof(p.className), p.classLen, className);
    if (!s->SendReliableToSlot(0, coop::net::ReliableKind::BuildingIntent, &p, sizeof(p))) return 0;
    ++g_stats.intentsSent;
    return p.reqId;
}

bool HostCommitPiece(uint32_t pieceId, uint8_t actorSlot, P::BuildOp op,
                     float x, float y, float z, float pitch, float yaw, float roll,
                     float health, uint8_t flags, const char* className) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return false;
    const std::string cls = className ? ClampStr(className, std::strlen(className), 40) : std::string{};
    if (op == P::BuildOp::Remove) {
        g_ledger.Remove(pieceId);
    } else if (op != P::BuildOp::Preview) {
        P::BuildPiece bp{};
        bp.pieceId = pieceId;
        bp.lastReqId = g_nextReqId++;
        if (g_nextReqId == 0) g_nextReqId = 1;
        bp.ownerSlot = actorSlot;
        bp.x = x; bp.y = y; bp.z = z;
        bp.pitch = pitch; bp.yaw = yaw; bp.roll = roll;
        bp.health = std::clamp(health, 0.0f, P::kMaxHealth);
        bp.flags = flags;
        bp.className = cls;
        g_ledger.PlaceOrUpdate(bp);
    }
    coop::net::BuildingStatePayload st{};
    st.reqId = g_nextReqId++;
    st.pieceId = pieceId;
    st.actorSlot = actorSlot;
    st.op = static_cast<uint8_t>(op);
    st.status = static_cast<uint8_t>(P::BuildStatus::Accepted);
    st.x = x; st.y = y; st.z = z;
    st.pitch = pitch; st.yaw = yaw; st.roll = roll;
    st.health = health;
    st.flags = flags;
    CopyWire(st.className, sizeof(st.className), st.classLen, cls);
    Broadcast(s, st);
    return true;
}

void OnIntent(int senderSlot, const coop::net::BuildingIntentPayload& p) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    if (senderSlot <= 0 || senderSlot >= static_cast<int>(coop::net::kMaxPeers)) return;

    const std::string cls = ClampStr(p.className, p.classLen, sizeof(p.className));
    P::DecisionInput in{};
    in.isHost = true;
    in.senderSlot = static_cast<uint8_t>(senderSlot);
    in.reqId = p.reqId;
    in.pieceId = p.pieceId;
    in.op = static_cast<P::BuildOp>(p.op);
    in.x = p.x; in.y = p.y; in.z = p.z;
    in.pitch = p.pitch; in.yaw = p.yaw; in.roll = p.roll;
    in.matCost = p.matCost;
    in.className = cls;
    in.checkDedup = true;
    // Distance check uses 0 for preview/metadata test intents when no puppet pose is readable yet.
    in.distCm = 0.0f;

    const P::DecisionResult res = P::DecideBuild(in, g_ledger, &g_dedup);
    coop::net::BuildingStatePayload st{};
    st.reqId = p.reqId;
    st.pieceId = p.pieceId;
    st.actorSlot = static_cast<uint8_t>(senderSlot);
    st.op = p.op;
    st.status = static_cast<uint8_t>(res.status);
    st.x = p.x; st.y = p.y; st.z = p.z;
    st.pitch = p.pitch; st.yaw = p.yaw; st.roll = p.roll;
    st.health = res.healthAfter;
    st.flags = p.flags;
    CopyWire(st.className, sizeof(st.className), st.classLen, cls);

    if (!res.Accepted()) {
        ++g_stats.intentsRefused;
        UE_LOGW("building_sync: REFUSE slot=%d req=%u piece=%u cls=%s status=%u",
                senderSlot, p.reqId, p.pieceId, cls.c_str(), static_cast<unsigned>(res.status));
        Broadcast(s, st, senderSlot);
        return;
    }

    ++g_stats.intentsAccepted;
    if (in.op == P::BuildOp::Remove) {
        g_ledger.Remove(p.pieceId);
    } else if (in.op != P::BuildOp::Preview) {
        P::BuildPiece bp{};
        bp.pieceId = p.pieceId;
        bp.lastReqId = p.reqId;
        bp.ownerSlot = static_cast<uint8_t>(senderSlot);
        bp.x = p.x; bp.y = p.y; bp.z = p.z;
        bp.pitch = p.pitch; bp.yaw = p.yaw; bp.roll = p.roll;
        bp.health = res.healthAfter;
        bp.flags = p.flags;
        bp.className = cls;
        g_ledger.PlaceOrUpdate(bp);
    }
    Broadcast(s, st);
    UE_LOGI("building_sync: ACCEPT slot=%d req=%u piece=%u cls=%s op=%u hp=%.1f",
            senderSlot, p.reqId, p.pieceId, cls.c_str(), static_cast<unsigned>(p.op), res.healthAfter);
}

void OnState(const coop::net::BuildingStatePayload& p) {
    if (static_cast<P::BuildStatus>(p.status) != P::BuildStatus::Accepted) {
        ++g_stats.intentsRefused;
        return;
    }
    ++g_stats.statesApplied;
    const auto op = static_cast<P::BuildOp>(p.op);
    if (op == P::BuildOp::Remove) {
        g_ledger.Remove(p.pieceId);
    } else if (op != P::BuildOp::Preview) {
        P::BuildPiece bp{};
        bp.pieceId = p.pieceId;
        bp.lastReqId = p.reqId;
        bp.ownerSlot = p.actorSlot;
        bp.x = p.x; bp.y = p.y; bp.z = p.z;
        bp.pitch = p.pitch; bp.yaw = p.yaw; bp.roll = p.roll;
        bp.health = p.health;
        bp.flags = p.flags;
        bp.className = ClampStr(p.className, p.classLen, sizeof(p.className));
        g_ledger.PlaceOrUpdate(bp);
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    const auto snap = g_ledger.Snapshot();
    for (const auto& bp : snap) {
        coop::net::BuildingStatePayload st{};
        st.reqId = bp.lastReqId;
        st.pieceId = bp.pieceId;
        st.actorSlot = bp.ownerSlot;
        st.op = static_cast<uint8_t>(P::BuildOp::Place);
        st.status = static_cast<uint8_t>(P::BuildStatus::Accepted);
        st.x = bp.x; st.y = bp.y; st.z = bp.z;
        st.pitch = bp.pitch; st.yaw = bp.yaw; st.roll = bp.roll;
        st.health = bp.health;
        st.flags = bp.flags;
        CopyWire(st.className, sizeof(st.className), st.classLen, bp.className);
        Broadcast(s, st, slot);
        ++g_stats.replaySent;
    }
    if (!snap.empty()) {
        UE_LOGI("building_sync: replayed %zu pieces to slot %d", snap.size(), slot);
    }
}

Stats DebugStats() {
    Stats out = g_stats;
    out.ledgerSize = g_ledger.Size();
    return out;
}

}  // namespace coop::building_sync
