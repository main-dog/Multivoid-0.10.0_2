// coop/world/content_sync.cpp -- see coop/world/content_sync.h.

#include "coop/world/content_sync.h"

#include "coop/net/session.h"
#include "coop/world/content_policy.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/engine/world_identity.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace coop::content_sync {
namespace {

namespace P = coop::content_policy;

std::atomic<coop::net::Session*> g_session{nullptr};
std::atomic<uint8_t> g_policyMode{static_cast<uint8_t>(P::ContentPolicyMode::AllowHostOnly)};
uint32_t g_nextReqId = 1;
P::ContentDedupWindow g_dedup;
P::ContentLedger g_ledger;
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

void Broadcast(coop::net::Session* s, const coop::net::ContentSyncStatePayload& st, int targetSlot = -1) {
    if (!s || !s->connected()) return;
    if (targetSlot >= 0) {
        s->SendReliableToSlot(targetSlot, coop::net::ReliableKind::ContentSyncState, &st, sizeof(st));
        return;
    }
    for (int slot = 1; slot < static_cast<int>(coop::net::kMaxPeers); ++slot) {
        if (!s->IsSlotWorldReady(slot)) continue;
        s->SendReliableToSlot(slot, coop::net::ReliableKind::ContentSyncState, &st, sizeof(st));
    }
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    ue_wrap::world_identity::CurrentWorld();
    g_worldGen = ue_wrap::world_identity::Generation();
}

void Tick() {}

void OnDisconnect() {
    UE_LOGI("content_sync: session end -- sent=%llu accepted=%llu refused=%llu applied=%llu replay=%llu ledger=%zu",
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

void SetPolicyMode(P::ContentPolicyMode mode) {
    g_policyMode.store(static_cast<uint8_t>(mode), std::memory_order_release);
}

P::ContentPolicyMode GetPolicyMode() {
    return static_cast<P::ContentPolicyMode>(g_policyMode.load(std::memory_order_acquire));
}

uint32_t ClientSendIntent(uint32_t targetEid, P::ContentKind kind,
                          uint64_t contentHash, uint8_t flags, const char* path) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client) return 0;
    coop::net::ContentSyncIntentPayload p{};
    p.reqId = g_nextReqId++;
    if (g_nextReqId == 0) g_nextReqId = 1;
    p.targetEid = targetEid;
    p.kind = static_cast<uint8_t>(kind);
    p.flags = flags;
    p.contentHash = contentHash;
    if (path) CopyWire(p.path, sizeof(p.path), p.pathLen, path);
    if (!s->SendReliableToSlot(0, coop::net::ReliableKind::ContentSyncIntent, &p, sizeof(p))) return 0;
    ++g_stats.intentsSent;
    return p.reqId;
}

bool HostCommitContent(uint32_t targetEid, uint8_t actorSlot, P::ContentKind kind,
                       uint64_t contentHash, uint8_t flags, const char* path) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return false;
    const std::string pstr = path ? ClampStr(path, std::strlen(path), 64) : std::string{};
    P::ContentEntry e{};
    e.targetEid = targetEid;
    e.lastReqId = g_nextReqId++;
    e.actorSlot = actorSlot;
    e.kind = kind;
    e.flags = flags;
    e.contentHash = contentHash;
    e.path = pstr;
    g_ledger.Record(e);

    coop::net::ContentSyncStatePayload st{};
    st.reqId = e.lastReqId;
    st.targetEid = targetEid;
    st.actorSlot = actorSlot;
    st.kind = static_cast<uint8_t>(kind);
    st.status = static_cast<uint8_t>(P::ContentStatus::Accepted);
    st.flags = flags;
    st.contentHash = contentHash;
    CopyWire(st.path, sizeof(st.path), st.pathLen, pstr);
    Broadcast(s, st);
    return true;
}

void OnIntent(int senderSlot, const coop::net::ContentSyncIntentPayload& p) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    if (senderSlot <= 0 || senderSlot >= static_cast<int>(coop::net::kMaxPeers)) return;

    const std::string pstr = ClampStr(p.path, p.pathLen, sizeof(p.path));
    P::DecisionInput in{};
    in.isHost = true;
    in.senderSlot = static_cast<uint8_t>(senderSlot);
    in.reqId = p.reqId;
    in.targetEid = p.targetEid;
    in.kind = p.kind;
    in.mode = GetPolicyMode();
    in.path = pstr;
    in.checkDedup = true;

    const P::ContentStatus status = P::DecideContent(in, &g_dedup);
    coop::net::ContentSyncStatePayload st{};
    st.reqId = p.reqId;
    st.targetEid = p.targetEid;
    st.actorSlot = static_cast<uint8_t>(senderSlot);
    st.kind = p.kind;
    st.status = static_cast<uint8_t>(status);
    st.flags = p.flags;
    st.contentHash = p.contentHash;
    CopyWire(st.path, sizeof(st.path), st.pathLen, pstr);

    if (status != P::ContentStatus::Accepted) {
        ++g_stats.intentsRefused;
        UE_LOGW("content_sync: REFUSE slot=%d req=%u eid=%u kind=%u path='%s' status=%u",
                senderSlot, p.reqId, p.targetEid, static_cast<unsigned>(p.kind),
                pstr.c_str(), static_cast<unsigned>(status));
        Broadcast(s, st, senderSlot);
        return;
    }

    ++g_stats.intentsAccepted;
    P::ContentEntry e{};
    e.targetEid = p.targetEid;
    e.lastReqId = p.reqId;
    e.actorSlot = static_cast<uint8_t>(senderSlot);
    e.kind = static_cast<P::ContentKind>(p.kind);
    e.flags = p.flags;
    e.contentHash = p.contentHash;
    e.path = pstr;
    g_ledger.Record(e);
    Broadcast(s, st);
    UE_LOGI("content_sync: ACCEPT slot=%d req=%u eid=%u kind=%u path='%s'",
            senderSlot, p.reqId, p.targetEid, static_cast<unsigned>(p.kind), pstr.c_str());
}

void OnState(const coop::net::ContentSyncStatePayload& p) {
    if (static_cast<P::ContentStatus>(p.status) != P::ContentStatus::Accepted) {
        ++g_stats.intentsRefused;
        return;
    }
    ++g_stats.statesApplied;
    P::ContentEntry e{};
    e.targetEid = p.targetEid;
    e.lastReqId = p.reqId;
    e.actorSlot = p.actorSlot;
    e.kind = static_cast<P::ContentKind>(p.kind);
    e.flags = p.flags;
    e.contentHash = p.contentHash;
    e.path = ClampStr(p.path, p.pathLen, sizeof(p.path));
    g_ledger.Record(e);
}

void QueueConnectBroadcastForSlot(int slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    const auto snap = g_ledger.Snapshot();
    for (const auto& e : snap) {
        coop::net::ContentSyncStatePayload st{};
        st.reqId = e.lastReqId;
        st.targetEid = e.targetEid;
        st.actorSlot = e.actorSlot;
        st.kind = static_cast<uint8_t>(e.kind);
        st.status = static_cast<uint8_t>(P::ContentStatus::Accepted);
        st.flags = e.flags;
        st.contentHash = e.contentHash;
        CopyWire(st.path, sizeof(st.path), st.pathLen, e.path);
        Broadcast(s, st, slot);
        ++g_stats.replaySent;
    }
    if (!snap.empty()) {
        UE_LOGI("content_sync: replayed %zu content entries to slot %d", snap.size(), slot);
    }
}

Stats DebugStats() {
    Stats out = g_stats;
    out.ledgerSize = g_ledger.Size();
    return out;
}

}  // namespace coop::content_sync
