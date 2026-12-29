// coop/props/rc_control_sync.cpp -- see coop/props/rc_control_sync.h.

#include "coop/props/rc_control_sync.h"

#include "coop/net/net_clock.h"
#include "coop/net/session.h"
#include "coop/props/rc_control_policy.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/engine/world_identity.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace coop::rc_control_sync {
namespace {

namespace P = coop::rc_control_policy;

std::atomic<coop::net::Session*> g_session{nullptr};
uint32_t g_nextReqId = 1;
P::RcLeaseTable g_leases;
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

void Broadcast(coop::net::Session* s, const coop::net::WorldActionStatePayload& st, int targetSlot = -1) {
    if (!s || !s->connected()) return;
    if (targetSlot >= 0) {
        s->SendReliableToSlot(targetSlot, coop::net::ReliableKind::WorldActionState, &st, sizeof(st));
        return;
    }
    for (int slot = 1; slot < static_cast<int>(coop::net::kMaxPeers); ++slot) {
        if (!s->IsSlotWorldReady(slot)) continue;
        s->SendReliableToSlot(slot, coop::net::ReliableKind::WorldActionState, &st, sizeof(st));
    }
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    ue_wrap::world_identity::CurrentWorld();
    g_worldGen = ue_wrap::world_identity::Generation();
}

void Tick() {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Host) return;
    const auto expired = g_leases.ExpireStale(coop::net::NowMs());
    for (uint32_t id : expired) {
        ++g_stats.autoReleased;
        coop::net::WorldActionStatePayload st{};
        st.targetId = id;
        st.actorSlot = 0;
        st.domain = kDomainId;
        st.op = static_cast<uint8_t>(P::RcOp::ReleaseLease);
        st.status = static_cast<uint8_t>(P::RcStatus::Accepted);
        Broadcast(s, st);
    }
}

void OnDisconnect() {
    UE_LOGI("rc_control_sync: session end -- sent=%llu accepted=%llu refused=%llu applied=%llu autoRel=%llu replay=%llu leases=%zu",
            static_cast<unsigned long long>(g_stats.intentsSent),
            static_cast<unsigned long long>(g_stats.intentsAccepted),
            static_cast<unsigned long long>(g_stats.intentsRefused),
            static_cast<unsigned long long>(g_stats.statesApplied),
            static_cast<unsigned long long>(g_stats.autoReleased),
            static_cast<unsigned long long>(g_stats.replaySent),
            g_leases.Size());
    ue_wrap::world_identity::CurrentWorld();
    const uint32_t gen = ue_wrap::world_identity::Generation();
    auto* s = g_session.load(std::memory_order_acquire);
    const bool keepHostWorld = (s && s->role() == coop::net::Role::Host && gen == g_worldGen);
    g_worldGen = gen;
    if (!keepHostWorld) {
        g_leases.Clear();
        g_stats = Stats{};
        g_nextReqId = 1;
    }
}

void OnPeerGone(uint8_t slot) {
    const auto released = g_leases.ReleaseAllForSlot(slot);
    if (released.empty()) return;
    auto* s = g_session.load(std::memory_order_acquire);
    for (uint32_t id : released) {
        ++g_stats.autoReleased;
        if (s && s->connected() && s->role() == coop::net::Role::Host) {
            coop::net::WorldActionStatePayload st{};
            st.targetId = id;
            st.actorSlot = slot;
            st.domain = kDomainId;
            st.op = static_cast<uint8_t>(P::RcOp::ReleaseLease);
            st.status = static_cast<uint8_t>(P::RcStatus::Accepted);
            Broadcast(s, st);
        }
        UE_LOGI("rc_control_sync: auto-released lease actor=%u from departed slot %u", id, static_cast<unsigned>(slot));
    }
}

uint32_t ClientSendOp(uint32_t actorId, P::RcOp op,
                      float x, float y, float z, float energy, uint8_t flags,
                      const char* className) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client) return 0;
    coop::net::WorldActionIntentPayload p{};
    p.reqId = g_nextReqId++;
    if (g_nextReqId == 0) g_nextReqId = 1;
    p.targetId = actorId;
    p.domain = kDomainId;
    p.op = static_cast<uint8_t>(op);
    p.x = x; p.y = y; p.z = z;
    p.fval = energy;
    p.flags = flags;
    if (className) CopyWire(p.className, sizeof(p.className), p.classLen, className);
    if (!s->SendReliableToSlot(0, coop::net::ReliableKind::WorldActionIntent, &p, sizeof(p))) return 0;
    ++g_stats.intentsSent;
    return p.reqId;
}

void OnIntent(int senderSlot, const coop::net::WorldActionIntentPayload& p) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    if (senderSlot <= 0 || senderSlot >= static_cast<int>(coop::net::kMaxPeers)) return;

    const std::string cls = ClampStr(p.className, p.classLen, sizeof(p.className));
    const uint64_t nowMs = coop::net::NowMs();
    const auto op = static_cast<P::RcOp>(p.op);
    P::RcStatus status = P::RcStatus::RefusedClass;
    if (op == P::RcOp::AcquireLease) {
        status = g_leases.Acquire(p.targetId, static_cast<uint8_t>(senderSlot), cls, nowMs);
    } else if (op == P::RcOp::ReleaseLease) {
        status = g_leases.Release(p.targetId, static_cast<uint8_t>(senderSlot));
    } else if (op == P::RcOp::UpdateState) {
        status = g_leases.Update(p.targetId, static_cast<uint8_t>(senderSlot),
                                 p.x, p.y, p.z, p.fval, p.flags, nowMs);
    }

    coop::net::WorldActionStatePayload st{};
    st.reqId = p.reqId;
    st.targetId = p.targetId;
    st.actorSlot = static_cast<uint8_t>(senderSlot);
    st.domain = kDomainId;
    st.op = p.op;
    st.status = static_cast<uint8_t>(status);
    st.x = p.x; st.y = p.y; st.z = p.z;
    st.fval = p.fval;
    st.flags = p.flags;
    CopyWire(st.className, sizeof(st.className), st.classLen, cls);

    if (status != P::RcStatus::Accepted) {
        ++g_stats.intentsRefused;
        UE_LOGW("rc_control_sync: REFUSE slot=%d actor=%u cls=%s op=%u status=%u",
                senderSlot, p.targetId, cls.c_str(), static_cast<unsigned>(p.op), static_cast<unsigned>(status));
        Broadcast(s, st, senderSlot);
        return;
    }

    ++g_stats.intentsAccepted;
    Broadcast(s, st);
    UE_LOGI("rc_control_sync: ACCEPT slot=%d actor=%u cls=%s op=%u energy=%.1f",
            senderSlot, p.targetId, cls.c_str(), static_cast<unsigned>(p.op), p.fval);
}

void OnState(const coop::net::WorldActionStatePayload& p) {
    if (static_cast<P::RcStatus>(p.status) != P::RcStatus::Accepted) {
        ++g_stats.intentsRefused;
        return;
    }
    ++g_stats.statesApplied;
    const auto op = static_cast<P::RcOp>(p.op);
    const std::string cls = ClampStr(p.className, p.classLen, sizeof(p.className));
    if (op == P::RcOp::AcquireLease) {
        g_leases.Acquire(p.targetId, p.actorSlot, cls, coop::net::NowMs());
    } else if (op == P::RcOp::ReleaseLease) {
        g_leases.Release(p.targetId, 0);
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    const auto snap = g_leases.Snapshot();
    for (const auto& l : snap) {
        coop::net::WorldActionStatePayload st{};
        st.targetId = l.actorId;
        st.actorSlot = l.pilotSlot;
        st.domain = kDomainId;
        st.op = static_cast<uint8_t>(P::RcOp::AcquireLease);
        st.status = static_cast<uint8_t>(P::RcStatus::Accepted);
        st.x = l.x; st.y = l.y; st.z = l.z;
        st.fval = l.energy;
        st.flags = l.flags;
        CopyWire(st.className, sizeof(st.className), st.classLen, l.className);
        Broadcast(s, st, slot);
        ++g_stats.replaySent;
    }
}

Stats DebugStats() {
    Stats out = g_stats;
    out.activeLeases = g_leases.Size();
    return out;
}

}  // namespace coop::rc_control_sync
