// coop/world/shot_sync.cpp -- see coop/world/shot_sync.h.

#include "coop/world/shot_sync.h"

#include "coop/net/session.h"
#include "coop/world/shot_policy.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/facts/function_row.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace coop::shot_sync {
namespace {

namespace P  = coop::shot_policy;
namespace R  = ue_wrap::reflection;
namespace SG = ue_wrap::script_gate;

// Existing AnyClass row verified in fingerprints_0.10.0_2.inc (line 859).
UE_FACT_FN(kRowAnyHandUse, "shot_sync", nullptr, L"playerHandUse_LMB", AnyClass);
constexpr int kTagHandUse = 0x53485401;  // 'SHT1'

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
bool g_settled = false;
uint32_t g_nextReqId = 1;

P::ShotDedupWindow g_dedup;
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

SG::Verdict OnHandUsePre(const SG::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || !call.object)
        return SG::Verdict::Run;
    void* cls = R::ClassOf(call.object);
    if (!cls) return SG::Verdict::Run;
    const std::wstring name = R::ToString(R::NameOf(cls));
    if (!P::IsAllowedShotClass(name)) return SG::Verdict::Run;
    // Allow base weapon graph to continue undisturbed unless intercepted by dedicated shot lane;
    // observe count is tracked for diagnostics.
    return SG::Verdict::Run;
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    ue_wrap::world_identity::CurrentWorld();
    g_worldGen = ue_wrap::world_identity::Generation();
    if (g_watched) return;
    g_watched = true;
    const bool ok = SG::WatchName(kRowAnyHandUse, kTagHandUse, &OnHandUsePre, nullptr);
    UE_LOGI("shot_sync: playerHandUse_LMB watch registered ok=%d", ok ? 1 : 0);
}

void Tick() {
    if (g_settled || !g_watched) return;
    SG::ResolvePendingNames();
    if (SG::NameWatchSettled(kRowAnyHandUse, kTagHandUse)) {
        g_settled = true;
        UE_LOGI("shot_sync: watch settled live=%d", SG::NameWatchLive(kRowAnyHandUse, kTagHandUse) ? 1 : 0);
    }
}

void OnDisconnect() {
    UE_LOGI("shot_sync: session end -- sent=%llu accepted=%llu refused=%llu applied=%llu muzzleOff=%llu",
            static_cast<unsigned long long>(g_stats.intentsSent),
            static_cast<unsigned long long>(g_stats.intentsAccepted),
            static_cast<unsigned long long>(g_stats.intentsRefused),
            static_cast<unsigned long long>(g_stats.statesApplied),
            static_cast<unsigned long long>(g_stats.muzzleOffsetsApplied));
    g_dedup.Clear();
    ue_wrap::world_identity::CurrentWorld();
    const uint32_t gen = ue_wrap::world_identity::Generation();
    auto* s = g_session.load(std::memory_order_acquire);
    const bool keepHostWorld = (s && s->role() == coop::net::Role::Host && gen == g_worldGen);
    g_worldGen = gen;
    if (!keepHostWorld) {
        g_stats = Stats{};
        g_nextReqId = 1;
    }
}

void OnPeerGone(uint8_t slot) {
    g_dedup.ClearSlot(slot);
}

uint32_t ClientSendShot(uint32_t shotId, P::ShotOp op,
                        float ox, float oy, float oz,
                        float dx, float dy, float dz,
                        const char* className) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client) return 0;
    coop::net::WorldActionIntentPayload p{};
    p.reqId = g_nextReqId++;
    if (g_nextReqId == 0) g_nextReqId = 1;
    p.targetId = shotId;
    p.domain = kDomainId;
    p.op = static_cast<uint8_t>(op);
    p.x = ox; p.y = oy; p.z = oz;
    p.dx = dx; p.dy = dy; p.dz = dz;
    p.fval = P::kDefaultMuzzleClearanceCm;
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
    P::DecisionInput in{};
    in.isHost = true;
    in.senderSlot = static_cast<uint8_t>(senderSlot);
    in.shotId = p.targetId;
    in.className = cls;
    in.origin = P::Vec3{p.x, p.y, p.z};
    in.dir = P::Vec3{p.dx, p.dy, p.dz};
    in.clearanceCm = (p.fval >= P::kDefaultMuzzleClearanceCm) ? p.fval : P::kDefaultMuzzleClearanceCm;
    in.checkDedup = true;

    const P::DecisionResult res = P::DecideShot(in, &g_dedup);
    coop::net::WorldActionStatePayload st{};
    st.reqId = p.reqId;
    st.targetId = p.targetId;
    st.actorSlot = static_cast<uint8_t>(senderSlot);
    st.domain = kDomainId;
    st.op = p.op;
    st.status = static_cast<uint8_t>(res.status);
    st.x = res.muzzleOrigin.x; st.y = res.muzzleOrigin.y; st.z = res.muzzleOrigin.z;
    st.dx = res.normDir.x; st.dy = res.normDir.y; st.dz = res.normDir.z;
    st.fval = in.clearanceCm;
    CopyWire(st.className, sizeof(st.className), st.classLen, cls);

    if (!res.Accepted()) {
        ++g_stats.intentsRefused;
        UE_LOGW("shot_sync: REFUSE slot=%d shot=%u cls=%s status=%u",
                senderSlot, p.targetId, cls.c_str(), static_cast<unsigned>(res.status));
        Broadcast(s, st, senderSlot);
        return;
    }

    ++g_stats.intentsAccepted;
    ++g_stats.muzzleOffsetsApplied;
    Broadcast(s, st);
    UE_LOGI("shot_sync: ACCEPT slot=%d shot=%u cls=%s muzzle=(%.1f,%.1f,%.1f)",
            senderSlot, p.targetId, cls.c_str(),
            res.muzzleOrigin.x, res.muzzleOrigin.y, res.muzzleOrigin.z);
}

void OnState(const coop::net::WorldActionStatePayload& p) {
    if (static_cast<P::ShotStatus>(p.status) != P::ShotStatus::Accepted) {
        ++g_stats.intentsRefused;
        return;
    }
    ++g_stats.statesApplied;
}

Stats DebugStats() {
    return g_stats;
}

}  // namespace coop::shot_sync
