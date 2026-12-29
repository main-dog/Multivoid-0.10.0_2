// coop/items/link_sync.cpp -- see coop/items/link_sync.h.

#include "coop/items/link_sync.h"

#include "coop/items/hook_anchor.h"
#include "coop/items/link_policy.h"
#include "coop/net/session.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/engine/world_identity.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace coop::link_sync {
namespace {

namespace P = coop::link_policy;

std::atomic<coop::net::Session*> g_session{nullptr};
uint32_t g_nextReqId = 1;
P::LinkDedupWindow g_dedup;
P::LinkLedger g_ledger;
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

void Broadcast(coop::net::Session* s, const coop::net::LinkSyncStatePayload& st, int targetSlot = -1) {
    if (!s || !s->connected()) return;
    if (targetSlot >= 0) {
        s->SendReliableToSlot(targetSlot, coop::net::ReliableKind::LinkSyncState, &st, sizeof(st));
        return;
    }
    for (int slot = 1; slot < static_cast<int>(coop::net::kMaxPeers); ++slot) {
        if (!s->IsSlotWorldReady(slot)) continue;
        s->SendReliableToSlot(slot, coop::net::ReliableKind::LinkSyncState, &st, sizeof(st));
    }
}

bool IsRemoveOp(P::LinkOp op) {
    return op == P::LinkOp::HookTake || op == P::LinkOp::HoseRemove ||
           op == P::LinkOp::WireDisconnect || op == P::LinkOp::LinkBreak;
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    ue_wrap::world_identity::CurrentWorld();
    g_worldGen = ue_wrap::world_identity::Generation();
}

void Tick() {}

void OnDisconnect() {
    UE_LOGI("link_sync: session end -- sent=%llu accepted=%llu refused=%llu applied=%llu replay=%llu ledger=%zu",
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

uint32_t ClientSendIntent(uint32_t linkId, P::LinkOp op,
                          uint32_t eidA, uint32_t eidB, float x, float y, float z, float maxDist,
                          uint8_t flags, const char* key) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client) return 0;
    coop::net::LinkSyncIntentPayload p{};
    p.reqId = g_nextReqId++;
    if (g_nextReqId == 0) g_nextReqId = 1;
    p.linkId = linkId;
    p.op = static_cast<uint8_t>(op);
    p.eidA = eidA;
    p.eidB = eidB;
    p.x = x; p.y = y; p.z = z;
    p.maxDist = maxDist;
    p.flags = flags;
    if (key) CopyWire(p.key, sizeof(p.key), p.keyLen, key);
    if (!s->SendReliableToSlot(0, coop::net::ReliableKind::LinkSyncIntent, &p, sizeof(p))) return 0;
    ++g_stats.intentsSent;
    return p.reqId;
}

bool HostCommitLink(uint32_t linkId, uint8_t actorSlot, P::LinkOp op,
                    uint32_t eidA, uint32_t eidB, float x, float y, float z, float maxDist,
                    uint8_t flags, const char* key) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return false;
    const std::string k = key ? ClampStr(key, std::strlen(key), 40) : std::string{};
    if (IsRemoveOp(op)) {
        g_ledger.Remove(linkId);
    } else {
        P::LinkEntry e{};
        e.linkId = linkId;
        e.lastReqId = g_nextReqId++;
        e.ownerSlot = actorSlot;
        e.op = op;
        e.eidA = eidA;
        e.eidB = eidB;
        e.x = x; e.y = y; e.z = z;
        e.maxDist = maxDist;
        e.flags = flags;
        e.key = k;
        g_ledger.Record(e);
    }
    coop::net::LinkSyncStatePayload st{};
    st.reqId = g_nextReqId++;
    st.linkId = linkId;
    st.actorSlot = actorSlot;
    st.op = static_cast<uint8_t>(op);
    st.status = static_cast<uint8_t>(P::LinkStatus::Accepted);
    st.eidA = eidA; st.eidB = eidB;
    st.x = x; st.y = y; st.z = z;
    st.maxDist = maxDist;
    st.flags = flags;
    CopyWire(st.key, sizeof(st.key), st.keyLen, k);
    Broadcast(s, st);
    return true;
}

void OnIntent(int senderSlot, const coop::net::LinkSyncIntentPayload& p) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    if (senderSlot <= 0 || senderSlot >= static_cast<int>(coop::net::kMaxPeers)) return;

    const std::string k = ClampStr(p.key, p.keyLen, sizeof(p.key));
    P::DecisionInput in{};
    in.isHost = true;
    in.senderSlot = static_cast<uint8_t>(senderSlot);
    in.reqId = p.reqId;
    in.linkId = p.linkId;
    in.op = p.op;
    in.eidA = p.eidA;
    in.eidB = p.eidB;
    in.x = p.x; in.y = p.y; in.z = p.z;
    in.maxDist = p.maxDist;
    in.distCm = 0.0f;
    in.checkDedup = true;

    const P::LinkStatus status = P::DecideLink(in, g_ledger, &g_dedup);
    coop::net::LinkSyncStatePayload st{};
    st.reqId = p.reqId;
    st.linkId = p.linkId;
    st.actorSlot = static_cast<uint8_t>(senderSlot);
    st.op = p.op;
    st.status = static_cast<uint8_t>(status);
    st.eidA = p.eidA; st.eidB = p.eidB;
    st.x = p.x; st.y = p.y; st.z = p.z;
    st.maxDist = p.maxDist;
    st.flags = p.flags;
    CopyWire(st.key, sizeof(st.key), st.keyLen, k);

    if (status != P::LinkStatus::Accepted) {
        ++g_stats.intentsRefused;
        UE_LOGW("link_sync: REFUSE slot=%d req=%u link=%u op=%u status=%u",
                senderSlot, p.reqId, p.linkId, static_cast<unsigned>(p.op), static_cast<unsigned>(status));
        Broadcast(s, st, senderSlot);
        return;
    }

    ++g_stats.intentsAccepted;
    const auto op = static_cast<P::LinkOp>(p.op);
    if (op == P::LinkOp::HookTake && !k.empty()) {
        // B17.2 (RAW-479, RAW-616): release anchored hook on host if present.
        const std::wstring wk(k.begin(), k.end());
        coop::hook_anchor::HostReleaseAnchoredByKey(wk, static_cast<uint8_t>(senderSlot));
    }
    if (IsRemoveOp(op)) {
        g_ledger.Remove(p.linkId);
    } else {
        P::LinkEntry e{};
        e.linkId = p.linkId;
        e.lastReqId = p.reqId;
        e.ownerSlot = static_cast<uint8_t>(senderSlot);
        e.op = op;
        e.eidA = p.eidA; e.eidB = p.eidB;
        e.x = p.x; e.y = p.y; e.z = p.z;
        e.maxDist = p.maxDist;
        e.flags = p.flags;
        e.key = k;
        g_ledger.Record(e);
    }
    Broadcast(s, st);
    UE_LOGI("link_sync: ACCEPT slot=%d req=%u link=%u op=%u key=%s",
            senderSlot, p.reqId, p.linkId, static_cast<unsigned>(p.op), k.c_str());
}

void OnState(const coop::net::LinkSyncStatePayload& p) {
    if (static_cast<P::LinkStatus>(p.status) != P::LinkStatus::Accepted) {
        ++g_stats.intentsRefused;
        return;
    }
    ++g_stats.statesApplied;
    const auto op = static_cast<P::LinkOp>(p.op);
    if (IsRemoveOp(op)) {
        g_ledger.Remove(p.linkId);
    } else {
        P::LinkEntry e{};
        e.linkId = p.linkId;
        e.lastReqId = p.reqId;
        e.ownerSlot = p.actorSlot;
        e.op = op;
        e.eidA = p.eidA; e.eidB = p.eidB;
        e.x = p.x; e.y = p.y; e.z = p.z;
        e.maxDist = p.maxDist;
        e.flags = p.flags;
        e.key = ClampStr(p.key, p.keyLen, sizeof(p.key));
        g_ledger.Record(e);
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    const auto snap = g_ledger.Snapshot();
    for (const auto& e : snap) {
        coop::net::LinkSyncStatePayload st{};
        st.reqId = e.lastReqId;
        st.linkId = e.linkId;
        st.actorSlot = e.ownerSlot;
        st.op = static_cast<uint8_t>(e.op);
        st.status = static_cast<uint8_t>(P::LinkStatus::Accepted);
        st.eidA = e.eidA; st.eidB = e.eidB;
        st.x = e.x; st.y = e.y; st.z = e.z;
        st.maxDist = e.maxDist;
        st.flags = e.flags;
        CopyWire(st.key, sizeof(st.key), st.keyLen, e.key);
        Broadcast(s, st, slot);
        ++g_stats.replaySent;
    }
    if (!snap.empty()) {
        UE_LOGI("link_sync: replayed %zu links to slot %d", snap.size(), slot);
    }
}

Stats DebugStats() {
    Stats out = g_stats;
    out.ledgerSize = g_ledger.Size();
    return out;
}

}  // namespace coop::link_sync
