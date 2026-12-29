// coop/props/child_break_sync.cpp -- B09.7 breakable child doors, saw-cut planks, crowbar return
// & reelbox lid scope watches (RAW-039/236/474/486/756).
#include "coop/props/child_break_sync.h"

#include "coop/element/portable_identity.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "ue_wrap/core/component_calls.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <set>
#include <string>

namespace coop::child_break_sync {
namespace {

namespace sg = ue_wrap::script_gate;
namespace GT = ue_wrap::game_thread;
namespace R  = ue_wrap::reflection;
using coop::net::ChildBreakIntentPayload;
using coop::net::ChildBreakStatePayload;
using coop::net::ReliableKind;
using coop::net::WireKeyFromString;
using coop::net::StringFromWireKey;

UE_FACT_FN(kRowBunkBroken,  "child_break_sync", L"prop_bunkhouseDoor_C", L"broken",            Declared);
UE_FACT_FN(kRowBunkFire,    "child_break_sync", L"prop_bunkhouseDoor_C", L"broken_fire",       Declared);
UE_FACT_FN(kRowPryBegin,    "child_break_sync", L"pryingCrowbar_C",      L"begin",             Declared);
UE_FACT_FN(kRowPryEnd,      "child_break_sync", L"pryingCrowbar_C",      L"End",               Declared);
UE_FACT_FN(kRowPryPlank,    "child_break_sync", L"prop_pryablePlank_C",  L"crowbarOpen",       Declared);
UE_FACT_FN(kRowPryRad,      "child_break_sync", L"radiator_C",           L"crowbarOpen",       Declared);
UE_FACT_FN(kRowPryTv,       "child_break_sync", L"securityTV_C",         L"crowbarOpen",       Declared);
UE_FACT_FN(kRowPlankCut,    "child_break_sync", L"customPlank_C",        L"cut",               Declared);
UE_FACT_FN(kRowSawRmb,      "child_break_sync", L"prop_saw_C",           L"playerHandUse_rmb", Declared);
UE_FACT_FN(kRowReelAction,  "child_break_sync", L"prop_reelbox_C",       L"actionOptionIndex", Declared);
UE_FACT_FN(kRowReelPutLid,  "child_break_sync", L"prop_reelbox_C",       L"putLidOn",          Declared);

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
std::set<std::wstring> g_brokenKeys;

void* FindBunkhouseByPortableKey(const std::wstring& key) {
    if (key.empty()) return nullptr;
    void* cls = ue_wrap::object_index::ClassByName(L"prop_bunkhouseDoor_C");
    if (!cls) return nullptr;
    struct Ctx { const std::wstring* key; void* found; } ctx{&key, nullptr};
    ue_wrap::object_index::ForEachInstance(cls, [](void* raw, void* obj, int32_t) {
        auto* c = static_cast<Ctx*>(raw);
        if (c->found || !obj || !R::IsLive(obj)) return;
        if (coop::element::PortableWireKey(obj) == *c->key) c->found = obj;
    }, &ctx);
    return ctx.found;
}

sg::Verdict OnBreakPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || c.fromOurCode || !c.object) return sg::Verdict::Run;
    const std::wstring key = coop::element::PortableWireKey(c.object);
    if (key.empty()) return sg::Verdict::Run;
    if (s->role() == coop::net::Role::Client) {
        ChildBreakIntentPayload p{};
        p.op = coop::net::child_break_op::kBunkhouseHit;
        WireKeyFromString(key, p.key);
        s->SendReliableToSlot(0, ReliableKind::ChildBreakIntent, &p, sizeof(p));
        return sg::Verdict::Cancel;
    }
    g_brokenKeys.insert(key);
    ChildBreakStatePayload st{};
    st.op = coop::net::child_break_op::kBunkhouseHit;
    st.broken = 1;
    WireKeyFromString(key, st.key);
    s->SendReliable(ReliableKind::ChildBreakState, &st, sizeof(st));
    return sg::Verdict::Run;
}

sg::Verdict OnSawCutPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode || !c.object)
        return sg::Verdict::Run;
    const std::wstring key = coop::element::PortableWireKey(c.object);
    if (key.empty()) return sg::Verdict::Run;
    ChildBreakIntentPayload p{};
    p.op = coop::net::child_break_op::kSawCut;
    WireKeyFromString(key, p.key);
    s->SendReliableToSlot(0, ReliableKind::ChildBreakIntent, &p, sizeof(p));
    return sg::Verdict::Cancel;
}

void OnBirthScopePost(const sg::Call&) {}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (!g_watched) {
        g_watched = true;
        sg::WatchName(kRowBunkBroken, 0x43424231, &OnBreakPre, nullptr);
        sg::WatchName(kRowBunkFire,   0x43424232, &OnBreakPre, nullptr);
        sg::WatchName(kRowPryBegin,   0x43425031, nullptr, &OnBirthScopePost);
        sg::WatchName(kRowPryEnd,     0x43425032, nullptr, &OnBirthScopePost);
        sg::WatchName(kRowPryPlank,   0x43425033, nullptr, &OnBirthScopePost);
        sg::WatchName(kRowPryRad,     0x43425034, nullptr, &OnBirthScopePost);
        sg::WatchName(kRowPryTv,      0x43425035, nullptr, &OnBirthScopePost);
        sg::WatchName(kRowPlankCut,   0x43425043, &OnSawCutPre, nullptr);
        sg::WatchName(kRowSawRmb,     0x43425352, nullptr, &OnBirthScopePost);
        sg::WatchName(kRowReelAction, 0x43425241, nullptr, &OnBirthScopePost);
        sg::WatchName(kRowReelPutLid, 0x43425250, nullptr, &OnBirthScopePost);
        UE_LOGI("child_break: B09.7 watches registered");
    }
}

void OnIntent(coop::net::Session& session, const ChildBreakIntentPayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || session.role() != coop::net::Role::Host || senderSlot < 1) return;
    const std::wstring key = StringFromWireKey(p.key);
    if (key.empty()) return;
    if (p.op == coop::net::child_break_op::kBunkhouseHit && !g_brokenKeys.count(key)) {
        if (void* actor = FindBunkhouseByPortableKey(key))
            ue_wrap::component_calls::CallParamlessNamed(actor, L"broken");
    }
    g_brokenKeys.insert(key);
    ChildBreakStatePayload st{};
    st.op = p.op;
    st.broken = 1;
    st.key = p.key;
    session.SendReliable(ReliableKind::ChildBreakState, &st, sizeof(st));
}

void OnState(const ChildBreakStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || senderSlot != 0) return;
    const std::wstring key = StringFromWireKey(p.key);
    if (key.empty()) return;
    if (p.op == coop::net::child_break_op::kBunkhouseHit && p.broken && g_brokenKeys.insert(key).second) {
        if (void* actor = FindBunkhouseByPortableKey(key))
            ue_wrap::component_calls::CallParamlessNamed(actor, L"broken");
    } else {
        g_brokenKeys.insert(key);
    }
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    for (const auto& k : g_brokenKeys) {
        ChildBreakStatePayload st{};
        st.op = coop::net::child_break_op::kBunkhouseHit;
        st.broken = 1;
        WireKeyFromString(k, st.key);
        s->SendReliableToSlot(peerSlot, ReliableKind::ChildBreakState, &st, sizeof(st));
    }
}

void OnDisconnect() {
    g_brokenKeys.clear();
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::child_break_sync
