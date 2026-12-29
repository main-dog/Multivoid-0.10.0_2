// coop/props/prop_verb_sync.cpp -- see coop/props/prop_verb_sync.h.

#include "coop/props/prop_verb_sync.h"

#include "coop/comms/chat_feed.h"
#include "coop/element/element.h"
#include "coop/element/registry.h"
#include "coop/net/net_clock.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/bucket_sync.h"
#include "coop/props/fireext_thrust_sync.h"
#include "coop/props/prop_verb_policy.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/actors/prop_use.h"
#include "ue_wrap/core/field_io.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/facts/function_row.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

namespace coop::prop_verb_sync {
namespace {

namespace E  = ue_wrap::engine;
namespace R  = ue_wrap::reflection;
namespace SG = ue_wrap::script_gate;
namespace P  = coop::prop_verb_policy;

// Existing AnyClass rows from fingerprints_0.10.0_2.inc (no synthetic rows needed).
UE_FACT_FN(kRowAnyAction, "prop_verb_sync", nullptr, L"actionOptionIndex", AnyClass);
UE_FACT_FN(kRowAnyDamage, "prop_verb_sync", nullptr, L"addDamage", AnyClass);

constexpr int kTagAction = 0x50564101;  // 'PVA1'
constexpr int kTagDamage = 0x50564402;  // 'PVD2'

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
bool g_settled = false;
uint32_t g_nextReqId = 1;

P::ReqDedupWindow g_dedup;
P::VerbStateLedger g_ledger;
Stats g_stats;

// Classes owned by dedicated modules / prop_act_request watches (skipped in AnyClass hook).
bool IsHandledByDedicatedWatch(const std::wstring& cls) {
    return cls == L"prop_food_mre_C";
}

std::string NarrowAscii(const std::wstring& ws) {
    std::string out;
    out.reserve(std::min<size_t>(ws.size(), 47));
    for (wchar_t ch : ws) {
        if (out.size() >= 47) break;
        out.push_back((ch >= 0 && ch < 128) ? static_cast<char>(ch) : '?');
    }
    return out;
}

std::string ClampStr(const char* src, size_t len, size_t cap) {
    if (!src) return {};
    const size_t n = std::min(len, cap);
    return std::string(src, n);
}

void CopyWire(char* dst, size_t cap, uint8_t& outLen, const std::string& src) {
    std::memset(dst, 0, cap);
    const size_t n = std::min(src.size(), cap);
    if (n > 0) std::memcpy(dst, src.data(), n);
    outLen = static_cast<uint8_t>(n);
}

coop::net::PropVerbKind ToWireVerb(P::VerbKind v) {
    return static_cast<coop::net::PropVerbKind>(static_cast<uint8_t>(v));
}

P::VerbKind FromWireVerb(uint8_t v) {
    return static_cast<P::VerbKind>(v);
}

void* ResolveActorByEid(uint32_t eid) {
    if (eid == 0 || eid == coop::element::kInvalidId) return nullptr;
    auto* el = coop::element::Registry::Get().Get(eid);
    return el ? el->GetActor() : nullptr;
}

uint32_t FindEidForActor(void* actor) {
    if (!actor) return 0;
    const auto eid = coop::element::Registry::Get().EidForActor(actor);
    return (eid == coop::element::kInvalidId) ? 0u : static_cast<uint32_t>(eid);
}

float ComputeSenderDistCm(int senderSlot, void* target) {
    if (senderSlot == 0 || !target) return 0.0f;
    auto* rp = coop::players::Registry::Get().Puppet(static_cast<uint8_t>(senderSlot));
    void* body = rp && rp->valid() ? rp->GetActor() : nullptr;
    if (!body) return 999999.0f;
    ue_wrap::FVector a{}, b{};
    if (!E::TryGetActorLocation(body, a) || !E::TryGetActorLocation(target, b)) return 999999.0f;
    const float dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

std::wstring MatchClassOrParent(void* obj, const P::PropVerbClassRule*& outRule) {
    outRule = nullptr;
    if (!obj) return {};
    void* cls = R::ClassOf(obj);
    for (int hop = 0; hop < 8 && cls; ++hop) {
        const std::wstring name = R::ToString(R::NameOf(cls));
        if (const auto* rule = P::FindRule(name)) {
            outRule = rule;
            return name;
        }
        cls = R::SuperStructOf(cls);
    }
    return {};
}

bool TryReadActionIndex(const SG::Call& call, int32_t& outIdx) {
    outIdx = 0;
    if (!call.locals || !call.function) return false;
    void* fn = call.function;
    int32_t off = R::FindPropertyOffset(fn, L"index");
    if (off < 0) off = R::FindPropertyOffset(fn, L"Index");
    if (off < 0) off = R::FindPropertyOffset(fn, L"action");
    if (off < 0) return false;
    outIdx = *reinterpret_cast<const int32_t*>(call.locals + off);
    return true;
}

bool TryReadDamageAmount(const SG::Call& call, float& outDmg) {
    outDmg = 1.0f;
    if (!call.locals || !call.function) return false;
    int32_t off = R::FindPropertyOffset(call.function, L"damage");
    if (off < 0) off = R::FindPropertyOffset(call.function, L"Damage");
    if (off < 0) off = R::FindPropertyOffset(call.function, L"dmg");
    if (off < 0) return false;
    const float v = *reinterpret_cast<const float*>(call.locals + off);
    if (!std::isfinite(v)) return false;
    outDmg = v;
    return true;
}

SG::Verdict OnActionPre(const SG::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || !call.object) return SG::Verdict::Run;
    if (s->role() != coop::net::Role::Client) return SG::Verdict::Run;
    const P::PropVerbClassRule* rule = nullptr;
    const std::wstring matched = MatchClassOrParent(call.object, rule);
    if (!rule || IsHandledByDedicatedWatch(matched)) return SG::Verdict::Run;
    if (rule->defaultVerb != P::VerbKind::ActionOption &&
        rule->defaultVerb != P::VerbKind::PlantHarvest &&
        rule->defaultVerb != P::VerbKind::Nametag &&
        rule->defaultVerb != P::VerbKind::PhotoFlash) {
        return SG::Verdict::Run;
    }
    int32_t idx = 0;
    TryReadActionIndex(call, idx);
    if (rule->allowedActionMin >= 0 && (idx < rule->allowedActionMin || idx > rule->allowedActionMax))
        return SG::Verdict::Run;
    const uint32_t eid = FindEidForActor(call.object);
    if (eid == 0) return SG::Verdict::Run;
    const std::string clsAscii = NarrowAscii(matched);
    ClientSendIntent(eid, ToWireVerb(rule->defaultVerb), idx, 0.0f, 0.0f, 0, clsAscii.c_str(), nullptr);
    return SG::Verdict::Cancel;
}

SG::Verdict OnDamagePre(const SG::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || !call.object) return SG::Verdict::Run;
    if (s->role() != coop::net::Role::Client) return SG::Verdict::Run;
    const P::PropVerbClassRule* rule = nullptr;
    const std::wstring matched = MatchClassOrParent(call.object, rule);
    if (!rule || rule->defaultVerb != P::VerbKind::Damage) return SG::Verdict::Run;
    const uint32_t eid = FindEidForActor(call.object);
    if (eid == 0) return SG::Verdict::Run;
    float dmg = 1.0f;
    TryReadDamageAmount(call, dmg);
    const std::string clsAscii = NarrowAscii(matched);
    ClientSendIntent(eid, coop::net::PropVerbKind::Damage, -1, dmg, 0.0f, 0, clsAscii.c_str(), nullptr);
    return SG::Verdict::Cancel;
}

void BroadcastState(coop::net::Session* s, const coop::net::PropVerbStatePayload& st, int targetSlot = -1) {
    if (!s || !s->connected()) return;
    if (targetSlot >= 0) {
        s->SendReliableToSlot(targetSlot, coop::net::ReliableKind::PropVerbState, &st, sizeof(st));
        return;
    }
    for (int slot = 1; slot < static_cast<int>(coop::net::kMaxPeers); ++slot) {
        if (!s->IsSlotWorldReady(slot)) continue;
        s->SendReliableToSlot(slot, coop::net::ReliableKind::PropVerbState, &st, sizeof(st));
    }
}

void SendRefusal(coop::net::Session* s, int senderSlot, const coop::net::PropVerbIntentPayload& p,
                 P::VerbStatus status) {
    coop::net::PropVerbStatePayload st{};
    st.reqId = p.reqId;
    st.eid = p.eid;
    st.actorSlot = static_cast<uint8_t>(senderSlot);
    st.verb = p.verb;
    st.status = static_cast<uint8_t>(status);
    st.actionIndex = p.actionIndex;
    st.value = p.value;
    st.value2 = p.value2;
    st.flags = p.flags;
    const std::string cls = ClampStr(p.className, p.classLen, sizeof(p.className));
    const std::string txt = ClampStr(p.text, p.textLen, sizeof(p.text));
    CopyWire(st.className, sizeof(st.className), st.classLen, cls);
    CopyWire(st.text, sizeof(st.text), st.textLen, txt);
    BroadcastState(s, st, senderSlot);
}

void ApplyStateToWorld(const coop::net::PropVerbStatePayload& p) {
    const auto verb = static_cast<coop::net::PropVerbKind>(p.verb);
    if (verb == coop::net::PropVerbKind::BucketEdit) {
        coop::bucket_sync::OnClientVerbState(p.eid, p.value, p.value2, p.flags);
        return;
    }
    if (verb == coop::net::PropVerbKind::FireExtState) {
        coop::fireext_thrust_sync::OnClientVerbState(p.eid, p.value, (p.flags & 1u) != 0);
        return;
    }
    void* actor = ResolveActorByEid(p.eid);
    if (!actor || !R::IsLive(actor)) return;

    if (verb == coop::net::PropVerbKind::Nametag && p.textLen > 0) {
        const std::string txt = ClampStr(p.text, p.textLen, sizeof(p.text));
        const std::wstring wtxt(txt.begin(), txt.end());
        const int32_t off = R::FindPropertyOffset(R::ClassOf(actor), L"name");
        if (off >= 0) {
            ue_wrap::field_io::WriteFStringField(actor, off, wtxt);
        }
        return;
    }
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (g_watched) return;
    g_watched = true;
    const bool okA = SG::WatchName(kRowAnyAction, kTagAction, &OnActionPre, nullptr);
    const bool okD = SG::WatchName(kRowAnyDamage, kTagDamage, &OnDamagePre, nullptr);
    UE_LOGI("prop_verb_sync: AnyClass watches registered action=%d damage=%d", okA ? 1 : 0, okD ? 1 : 0);
}

void Tick() {
    if (g_settled || !g_watched) return;
    SG::ResolvePendingNames();
    if (SG::NameWatchSettled(kRowAnyAction, kTagAction) && SG::NameWatchSettled(kRowAnyDamage, kTagDamage)) {
        g_settled = true;
        UE_LOGI("prop_verb_sync: watches settled (actionLive=%d damageLive=%d)",
                SG::NameWatchLive(kRowAnyAction, kTagAction) ? 1 : 0,
                SG::NameWatchLive(kRowAnyDamage, kTagDamage) ? 1 : 0);
    }
}

void OnDisconnect() {
    UE_LOGI("prop_verb_sync: session end -- sent=%llu accepted=%llu refused=%llu applied=%llu replay=%llu ledger=%zu",
            static_cast<unsigned long long>(g_stats.intentsSent),
            static_cast<unsigned long long>(g_stats.intentsAccepted),
            static_cast<unsigned long long>(g_stats.intentsRefused),
            static_cast<unsigned long long>(g_stats.statesApplied),
            static_cast<unsigned long long>(g_stats.replaySent),
            g_ledger.Size());
    g_dedup.Clear();
    g_ledger.Clear();
    g_stats = Stats{};
    g_nextReqId = 1;
}

void OnPeerGone(uint8_t slot) {
    g_dedup.ClearSlot(slot);
}

ue_wrap::script_gate::Verdict InterceptClientAction(const ue_wrap::script_gate::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || !call.object)
        return SG::Verdict::Run;
    const P::PropVerbClassRule* rule = nullptr;
    const std::wstring matched = MatchClassOrParent(call.object, rule);
    if (!rule) return SG::Verdict::Run;
    int32_t idx = 4;
    TryReadActionIndex(call, idx);
    const uint32_t eid = FindEidForActor(call.object);
    if (eid == 0) return SG::Verdict::Cancel;
    const std::string clsAscii = NarrowAscii(matched);
    ClientSendIntent(eid, ToWireVerb(rule->defaultVerb), idx, 0.0f, 0.0f, 0, clsAscii.c_str(), nullptr);
    UE_LOGI("prop_verb_sync: intercepted client %s action=%d eid=%u", clsAscii.c_str(), idx, eid);
    return SG::Verdict::Cancel;
}

uint32_t ClientSendIntent(uint32_t eid, coop::net::PropVerbKind verb,
                          int32_t actionIndex, float value, float value2, uint8_t flags,
                          const char* className, const char* text) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client) return 0;
    coop::net::PropVerbIntentPayload p{};
    p.reqId = g_nextReqId++;
    if (g_nextReqId == 0) g_nextReqId = 1;
    p.eid = eid;
    p.verb = static_cast<uint8_t>(verb);
    p.actionIndex = actionIndex;
    p.value = value;
    p.value2 = value2;
    p.flags = flags;
    if (className) CopyWire(p.className, sizeof(p.className), p.classLen, className);
    if (text) CopyWire(p.text, sizeof(p.text), p.textLen, text);
    if (!s->SendReliableToSlot(0, coop::net::ReliableKind::PropVerbIntent, &p, sizeof(p))) {
        UE_LOGW("prop_verb_sync: send intent req=%u eid=%u failed", p.reqId, p.eid);
        return 0;
    }
    ++g_stats.intentsSent;
    return p.reqId;
}

bool HostCommitState(uint32_t eid, uint8_t actorSlot, coop::net::PropVerbKind verb,
                     int32_t actionIndex, float value, float value2, uint8_t flags,
                     const char* className, const char* text) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return false;
    P::LedgerEntry entry{};
    entry.eid = eid;
    entry.lastReqId = g_nextReqId++;
    if (g_nextReqId == 0) g_nextReqId = 1;
    entry.actorSlot = actorSlot;
    entry.verb = FromWireVerb(static_cast<uint8_t>(verb));
    entry.actionIndex = actionIndex;
    entry.value = value;
    entry.value2 = value2;
    entry.flags = flags;
    if (className) entry.className = ClampStr(className, std::strlen(className), 48);
    if (text) entry.text = ClampStr(text, std::strlen(text), 32);
    g_ledger.Record(entry);

    coop::net::PropVerbStatePayload st{};
    st.reqId = entry.lastReqId;
    st.eid = entry.eid;
    st.actorSlot = entry.actorSlot;
    st.verb = static_cast<uint8_t>(verb);
    st.status = static_cast<uint8_t>(P::VerbStatus::Accepted);
    st.actionIndex = entry.actionIndex;
    st.value = entry.value;
    st.value2 = entry.value2;
    st.flags = entry.flags;
    CopyWire(st.className, sizeof(st.className), st.classLen, entry.className);
    CopyWire(st.text, sizeof(st.text), st.textLen, entry.text);
    BroadcastState(s, st);
    return true;
}

void OnIntent(int senderSlot, const coop::net::PropVerbIntentPayload& p) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    if (senderSlot <= 0 || senderSlot >= static_cast<int>(coop::net::kMaxPeers)) return;

    const std::string cls = ClampStr(p.className, p.classLen, sizeof(p.className));
    const std::string txt = ClampStr(p.text, p.textLen, sizeof(p.text));
    void* actor = ResolveActorByEid(p.eid);

    P::DecisionInput in{};
    in.isHost = true;
    in.senderSlot = static_cast<uint8_t>(senderSlot);
    in.reqId = p.reqId;
    in.verb = FromWireVerb(p.verb);
    in.actionIndex = p.actionIndex;
    in.value = p.value;
    in.value2 = p.value2;
    in.currentValue = 1.0f;
    P::LedgerEntry prev{};
    if (g_ledger.Lookup(p.eid, prev) && in.verb == P::VerbKind::FireExtState) {
        in.currentValue = prev.value;
    }
    in.distCm = actor ? ComputeSenderDistCm(senderSlot, actor) : 0.0f;
    in.maxReachCm = P::kDefaultMaxReachCm;
    in.className = cls;
    in.checkDedup = true;
    in.nowMs = coop::net::NowMs();

    const P::DecisionResult res = P::DecideVerb(in, &g_dedup);
    if (!res.Accepted()) {
        ++g_stats.intentsRefused;
        UE_LOGW("prop_verb_sync: REFUSE slot=%d req=%u eid=%u cls=%s verb=%u status=%u dist=%.1f",
                senderSlot, p.reqId, p.eid, cls.c_str(), static_cast<unsigned>(p.verb),
                static_cast<unsigned>(res.status), in.distCm);
        SendRefusal(s, senderSlot, p, res.status);
        return;
    }

    ++g_stats.intentsAccepted;
    P::LedgerEntry entry{};
    entry.eid = p.eid;
    entry.lastReqId = p.reqId;
    entry.actorSlot = static_cast<uint8_t>(senderSlot);
    entry.verb = in.verb;
    entry.actionIndex = p.actionIndex;
    entry.value = res.acceptedValue;
    entry.value2 = res.acceptedValue2;
    entry.flags = p.flags;
    entry.className = cls;
    entry.text = txt;
    g_ledger.Record(entry);

    coop::net::PropVerbStatePayload st{};
    st.reqId = p.reqId;
    st.eid = p.eid;
    st.actorSlot = static_cast<uint8_t>(senderSlot);
    st.verb = p.verb;
    st.status = static_cast<uint8_t>(P::VerbStatus::Accepted);
    st.actionIndex = p.actionIndex;
    st.value = res.acceptedValue;
    st.value2 = res.acceptedValue2;
    st.flags = p.flags;
    CopyWire(st.className, sizeof(st.className), st.classLen, cls);
    CopyWire(st.text, sizeof(st.text), st.textLen, txt);

    if (actor && R::IsLive(actor)) {
        ApplyStateToWorld(st);
    }
    BroadcastState(s, st);
    UE_LOGI("prop_verb_sync: ACCEPT slot=%d req=%u eid=%u cls=%s verb=%u val=%.2f/%.2f",
            senderSlot, p.reqId, p.eid, cls.c_str(), static_cast<unsigned>(p.verb),
            st.value, st.value2);
}

void OnState(const coop::net::PropVerbStatePayload& p) {
    const auto status = static_cast<P::VerbStatus>(p.status);
    if (status != P::VerbStatus::Accepted) {
        ++g_stats.intentsRefused;
        UE_LOGW("prop_verb_sync: host refused req=%u eid=%u status=%u", p.reqId, p.eid,
                static_cast<unsigned>(p.status));
        return;
    }
    ++g_stats.statesApplied;
    const std::string cls = ClampStr(p.className, p.classLen, sizeof(p.className));
    const std::string txt = ClampStr(p.text, p.textLen, sizeof(p.text));
    P::LedgerEntry entry{};
    entry.eid = p.eid;
    entry.lastReqId = p.reqId;
    entry.actorSlot = p.actorSlot;
    entry.verb = FromWireVerb(p.verb);
    entry.actionIndex = p.actionIndex;
    entry.value = p.value;
    entry.value2 = p.value2;
    entry.flags = p.flags;
    entry.className = cls;
    entry.text = txt;
    g_ledger.Record(entry);
    ApplyStateToWorld(p);
    UE_LOGI("prop_verb_sync: APPLIED req=%u eid=%u cls=%s verb=%u val=%.2f/%.2f",
            p.reqId, p.eid, cls.c_str(), static_cast<unsigned>(p.verb), p.value, p.value2);
}

void QueueConnectBroadcastForSlot(int slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    const auto snap = g_ledger.Snapshot();
    for (const auto& entry : snap) {
        coop::net::PropVerbStatePayload st{};
        st.reqId = entry.lastReqId;
        st.eid = entry.eid;
        st.actorSlot = entry.actorSlot;
        st.verb = static_cast<uint8_t>(ToWireVerb(entry.verb));
        st.status = static_cast<uint8_t>(P::VerbStatus::Accepted);
        st.actionIndex = entry.actionIndex;
        st.value = entry.value;
        st.value2 = entry.value2;
        st.flags = entry.flags;
        CopyWire(st.className, sizeof(st.className), st.classLen, entry.className);
        CopyWire(st.text, sizeof(st.text), st.textLen, entry.text);
        BroadcastState(s, st, slot);
        ++g_stats.replaySent;
    }
    if (!snap.empty()) {
        UE_LOGI("prop_verb_sync: replayed %zu ledger entries to slot %d", snap.size(), slot);
    }
}

Stats DebugStats() {
    Stats out = g_stats;
    out.ledgerSize = g_ledger.Size();
    return out;
}

}  // namespace coop::prop_verb_sync
