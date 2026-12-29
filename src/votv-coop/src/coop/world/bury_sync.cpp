// coop/world/bury_sync.cpp -- see coop/world/bury_sync.h.

#include "coop/world/bury_sync.h"

#include "coop/net/session.h"
#include "coop/world/bury_policy.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/facts/function_row.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace coop::bury_sync {
namespace {

namespace P  = coop::bury_policy;
namespace SG = ue_wrap::script_gate;

// Existing Declared rows verified in fingerprints_0.10.0_2.inc (lines 496, 590).
UE_FACT_FN(kRowCoalVeinDamage, "bury_sync", L"prop_coalVein_C", L"damageByPlayer", Declared);
UE_FACT_FN(kRowShovelHit, "bury_sync", L"prop_shovel_C", L"shovelHit", Declared);

constexpr int kTagVein = 0x42525901;   // 'BRY1'
constexpr int kTagShovel = 0x42525902; // 'BRY2'

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
bool g_settled = false;
uint32_t g_nextReqId = 1;

P::MoundLedger g_mounds;
P::VeinMineTracker g_veins;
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

SG::Verdict OnVeinPre(const SG::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || !call.object)
        return SG::Verdict::Run;
    return SG::Verdict::Run;
}

SG::Verdict OnShovelPre(const SG::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || !call.object)
        return SG::Verdict::Run;
    return SG::Verdict::Run;
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    ue_wrap::world_identity::CurrentWorld();
    g_worldGen = ue_wrap::world_identity::Generation();
    if (g_watched) return;
    g_watched = true;
    const bool okV = SG::WatchName(kRowCoalVeinDamage, kTagVein, &OnVeinPre, nullptr);
    const bool okS = SG::WatchName(kRowShovelHit, kTagShovel, &OnShovelPre, nullptr);
    UE_LOGI("bury_sync: watches registered vein=%d shovel=%d", okV ? 1 : 0, okS ? 1 : 0);
}

void Tick() {
    if (g_settled || !g_watched) return;
    SG::ResolvePendingNames();
    if (SG::NameWatchSettled(kRowCoalVeinDamage, kTagVein) &&
        SG::NameWatchSettled(kRowShovelHit, kTagShovel)) {
        g_settled = true;
        UE_LOGI("bury_sync: watches settled veinLive=%d shovelLive=%d",
                SG::NameWatchLive(kRowCoalVeinDamage, kTagVein) ? 1 : 0,
                SG::NameWatchLive(kRowShovelHit, kTagShovel) ? 1 : 0);
    }
}

void OnDisconnect() {
    UE_LOGI("bury_sync: session end -- sent=%llu accepted=%llu refused=%llu digs=%llu dupRef=%llu drops=%llu replay=%llu mounds=%zu",
            static_cast<unsigned long long>(g_stats.intentsSent),
            static_cast<unsigned long long>(g_stats.intentsAccepted),
            static_cast<unsigned long long>(g_stats.intentsRefused),
            static_cast<unsigned long long>(g_stats.digsAwarded),
            static_cast<unsigned long long>(g_stats.duplicateDigsRefused),
            static_cast<unsigned long long>(g_stats.oreDrops),
            static_cast<unsigned long long>(g_stats.replaySent),
            g_mounds.Size());
    ue_wrap::world_identity::CurrentWorld();
    const uint32_t gen = ue_wrap::world_identity::Generation();
    auto* s = g_session.load(std::memory_order_acquire);
    const bool keepHostWorld = (s && s->role() == coop::net::Role::Host && gen == g_worldGen);
    g_worldGen = gen;
    if (!keepHostWorld) {
        g_mounds.Clear();
        g_veins.Clear();
        g_stats = Stats{};
        g_nextReqId = 1;
    }
}

void OnPeerGone(uint8_t /*slot*/) {}

bool HostSeedMound(uint32_t moundId, float x, float y, float z, const char* lootClass) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host || moundId == 0 || !P::FiniteLoc(x, y, z)) return false;
    P::MoundRecord m{};
    m.moundId = moundId;
    m.x = x; m.y = y; m.z = z;
    m.state = P::MoundState::Buried;
    m.lastReqId = g_nextReqId++;
    if (lootClass) m.lootClass = ClampStr(lootClass, std::strlen(lootClass), 40);
    g_mounds.Upsert(m);

    coop::net::WorldActionStatePayload st{};
    st.reqId = m.lastReqId;
    st.targetId = moundId;
    st.actorSlot = 0;
    st.domain = kDomainId;
    st.op = static_cast<uint8_t>(P::BuryOp::PlaceMound);
    st.status = static_cast<uint8_t>(P::BuryStatus::Accepted);
    st.x = x; st.y = y; st.z = z;
    st.flags = static_cast<uint8_t>(m.state);
    CopyWire(st.className, sizeof(st.className), st.classLen, m.lootClass);
    Broadcast(s, st);
    return true;
}

uint32_t ClientSendIntent(uint32_t targetId, P::BuryOp op,
                          float x, float y, float z, float radiusOrVal,
                          const char* className) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client) return 0;
    coop::net::WorldActionIntentPayload p{};
    p.reqId = g_nextReqId++;
    if (g_nextReqId == 0) g_nextReqId = 1;
    p.targetId = targetId;
    p.domain = kDomainId;
    p.op = static_cast<uint8_t>(op);
    p.x = x; p.y = y; p.z = z;
    p.fval = radiusOrVal;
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
    coop::net::WorldActionStatePayload st{};
    st.reqId = p.reqId;
    st.targetId = p.targetId;
    st.actorSlot = static_cast<uint8_t>(senderSlot);
    st.domain = kDomainId;
    st.op = p.op;
    st.x = p.x; st.y = p.y; st.z = p.z;
    st.fval = p.fval;
    CopyWire(st.className, sizeof(st.className), st.classLen, cls);

    if (!P::FiniteLoc(p.x, p.y, p.z)) {
        st.status = static_cast<uint8_t>(P::BuryStatus::RefusedBounds);
        ++g_stats.intentsRefused;
        Broadcast(s, st, senderSlot);
        return;
    }

    const auto op = static_cast<P::BuryOp>(p.op);
    if (op == P::BuryOp::DetectMound) {
        P::MoundRecord hit{};
        float dist = 0.0f;
        const float rad = (p.fval > 0.0f && p.fval <= 5000.0f) ? p.fval : P::kDefaultDetectorRadiusCm;
        if (!g_mounds.QueryNearestMound(p.x, p.y, p.z, rad, hit, dist)) {
            st.status = static_cast<uint8_t>(P::BuryStatus::RefusedNotFound);
            ++g_stats.intentsRefused;
            Broadcast(s, st, senderSlot);
            return;
        }
        g_mounds.MarkDetected(hit.moundId, p.reqId);
        st.targetId = hit.moundId;
        st.x = hit.x; st.y = hit.y; st.z = hit.z;
        st.fval = dist;
        st.flags = static_cast<uint8_t>(P::MoundState::Detected);
        st.status = static_cast<uint8_t>(P::BuryStatus::Accepted);
        CopyWire(st.className, sizeof(st.className), st.classLen, hit.lootClass);
        ++g_stats.intentsAccepted;
        Broadcast(s, st);
        UE_LOGI("bury_sync: DETECT slot=%d mound=%u dist=%.1f", senderSlot, hit.moundId, dist);
        return;
    }

    if (op == P::BuryOp::DigMound) {
        const P::BuryStatus status = g_mounds.DigMound(p.targetId, static_cast<uint8_t>(senderSlot), p.reqId);
        st.status = static_cast<uint8_t>(status);
        if (status != P::BuryStatus::Accepted) {
            ++g_stats.intentsRefused;
            if (status == P::BuryStatus::RefusedAlreadyDug) ++g_stats.duplicateDigsRefused;
            UE_LOGW("bury_sync: REFUSE DIG slot=%d mound=%u status=%u",
                    senderSlot, p.targetId, static_cast<unsigned>(status));
            Broadcast(s, st, senderSlot);
            return;
        }
        st.flags = static_cast<uint8_t>(P::MoundState::Dug);
        ++g_stats.intentsAccepted;
        ++g_stats.digsAwarded;
        Broadcast(s, st);
        UE_LOGI("bury_sync: DIG AWARDED slot=%d mound=%u", senderSlot, p.targetId);
        return;
    }

    if (op == P::BuryOp::MineVein) {
        if (!P::IsMiningClassAscii(cls) || p.targetId == 0) {
            st.status = static_cast<uint8_t>(P::BuryStatus::RefusedClass);
            ++g_stats.intentsRefused;
            Broadcast(s, st, senderSlot);
            return;
        }
        const bool dropped = g_veins.RecordHit(p.targetId);
        if (dropped) ++g_stats.oreDrops;
        st.status = static_cast<uint8_t>(P::BuryStatus::Accepted);
        st.flags = dropped ? 1u : 0u;
        ++g_stats.intentsAccepted;
        Broadcast(s, st);
        UE_LOGI("bury_sync: MINE slot=%d vein=%u cls=%s dropped=%d",
                senderSlot, p.targetId, cls.c_str(), dropped ? 1 : 0);
        return;
    }

    st.status = static_cast<uint8_t>(P::BuryStatus::RefusedOp);
    ++g_stats.intentsRefused;
    Broadcast(s, st, senderSlot);
}

void OnState(const coop::net::WorldActionStatePayload& p) {
    if (static_cast<P::BuryStatus>(p.status) != P::BuryStatus::Accepted) {
        ++g_stats.intentsRefused;
        return;
    }
    ++g_stats.statesApplied;
    const auto op = static_cast<P::BuryOp>(p.op);
    if (op == P::BuryOp::PlaceMound || op == P::BuryOp::DetectMound || op == P::BuryOp::DigMound) {
        P::MoundRecord m{};
        m.moundId = p.targetId;
        m.x = p.x; m.y = p.y; m.z = p.z;
        m.state = static_cast<P::MoundState>(p.flags);
        m.awardedSlot = p.actorSlot;
        m.lastReqId = p.reqId;
        m.lootClass = ClampStr(p.className, p.classLen, sizeof(p.className));
        g_mounds.Upsert(m);
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    const auto snap = g_mounds.Snapshot();
    for (const auto& m : snap) {
        coop::net::WorldActionStatePayload st{};
        st.reqId = m.lastReqId;
        st.targetId = m.moundId;
        st.actorSlot = m.awardedSlot;
        st.domain = kDomainId;
        st.op = static_cast<uint8_t>(P::BuryOp::PlaceMound);
        st.status = static_cast<uint8_t>(P::BuryStatus::Accepted);
        st.x = m.x; st.y = m.y; st.z = m.z;
        st.flags = static_cast<uint8_t>(m.state);
        CopyWire(st.className, sizeof(st.className), st.classLen, m.lootClass);
        Broadcast(s, st, slot);
        ++g_stats.replaySent;
    }
    if (!snap.empty()) {
        UE_LOGI("bury_sync: replayed %zu mounds to slot %d", snap.size(), slot);
    }
}

Stats DebugStats() {
    Stats out = g_stats;
    out.moundCount = g_mounds.Size();
    return out;
}

}  // namespace coop::bury_sync
