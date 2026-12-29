// coop/interactables/gasoline_sync.cpp -- B09.9 cremator valve, gas can fuel & woodchipper feed/chippingSnd.
#include "coop/interactables/gasoline_sync.h"

#include "coop/element/intent_authority.h"
#include "coop/interactables/interactable_sync.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/props/prop_key_index.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/component_calls.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/devices/cremator.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <string>

namespace coop::gasoline_sync {
namespace {

namespace sg = ue_wrap::script_gate;
namespace GT = ue_wrap::game_thread;
namespace R  = ue_wrap::reflection;
namespace go = coop::net::gas_op;
using coop::net::GasolineIntentPayload;
using coop::net::GasolineStatePayload;
using coop::net::WoodchipperFeedIntentPayload;
using coop::net::ReliableKind;
using coop::net::WireKeyFromString;
using coop::net::StringFromWireKey;

UE_FACT_FN(kRowChipCan,     "gasoline_sync", L"woodchipper_C", L"canChip",           Declared);
UE_FACT_FN(kRowChip,        "gasoline_sync", L"woodchipper_C", L"chip",              Declared);
UE_FACT_FN(kRowChipSnd,     "gasoline_sync", L"woodchipper_C", L"chippingSnd",       Declared);
UE_FACT_FN(kRowCremUpdPour, "gasoline_sync", L"cremator_C",    L"updPour",           Declared);
UE_FACT_FN(kRowCremPourOut, "gasoline_sync", L"cremator_C",    L"pourOut",           Declared);
UE_FACT_FN(kRowCremTimer,   "gasoline_sync", L"cremator_C",    L"pouringTimer",      Declared);
UE_FACT_FN(kRowCremGetFuel, "gasoline_sync", L"cremator_C",    L"getGascanFuel",     Declared);
UE_FACT_FN(kRowGasPour,     "gasoline_sync", L"prop_gascan_C", L"gascanFuel",        Declared);
UE_FACT_FN(kRowGasGetFuel,  "gasoline_sync", L"prop_gascan_C", L"getFuel",           Declared);
UE_FACT_FN(kRowGasAction,   "gasoline_sync", L"prop_gascan_C", L"actionOptionIndex", Declared);

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;

bool ReadBool(void* obj, const wchar_t* name) {
    int32_t off = -1; uint8_t mask = 0;
    if (!obj || !R::FindBoolProperty(R::ClassOf(obj), name, off, mask)) return false;
    return (*(static_cast<const uint8_t*>(obj) + off) & mask) != 0;
}
void WriteBool(void* obj, const wchar_t* name, bool v) {
    int32_t off = -1; uint8_t mask = 0;
    if (!obj || !R::FindBoolProperty(R::ClassOf(obj), name, off, mask)) return;
    uint8_t& b = *(static_cast<uint8_t*>(obj) + off);
    b = v ? static_cast<uint8_t>(b | mask) : static_cast<uint8_t>(b & ~mask);
}
float ReadFloat(void* obj, const wchar_t* name, float def = 0.f) {
    if (!obj) return def;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off < 0) return def;
    float v = def;
    std::memcpy(&v, static_cast<const uint8_t*>(obj) + off, sizeof(v));
    return std::isfinite(v) ? v : def;
}
void WriteFloat(void* obj, const wchar_t* name, float v) {
    if (!obj || !std::isfinite(v)) return;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off >= 0) std::memcpy(static_cast<uint8_t*>(obj) + off, &v, sizeof(v));
}

void OnWatchNoOp(const sg::Call&) {}

sg::Verdict OnGasPourPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode || !c.object)
        return sg::Verdict::Run;
    const std::wstring key = ue_wrap::prop::GetKeyString(c.object);
    if (key.empty() || key == L"None") return sg::Verdict::Run;
    GasolineIntentPayload p{};
    p.op = go::kCanPour;
    WireKeyFromString(key, p.key);
    s->SendReliableToSlot(0, ReliableKind::GasolineIntent, &p, sizeof(p));
    return sg::Verdict::Cancel;
}

void BroadcastCremator(coop::net::Session& s, void* crem, int onlySlot = -1) {
    if (!crem || !R::IsLive(crem) || !ue_wrap::cremator::IsCremator(crem)) return;
    const std::wstring key = coop::interactable_sync::CrematorKey(crem);
    if (key.empty() || key == L"None") return;
    float amt = 0.f;
    ue_wrap::cremator::ReadGasAmount(crem, amt);
    GasolineStatePayload st{};
    st.op = go::kCremator;
    st.flags = (ReadBool(crem, L"pouring") ? 1u : 0u) | (ReadBool(crem, L"isNozzleInGascan") ? 2u : 0u);
    st.amount = std::isfinite(amt) ? amt : 0.f;
    WireKeyFromString(key, st.key);
    if (onlySlot >= 0) s.SendReliableToSlot(onlySlot, ReliableKind::GasolineState, &st, sizeof(st));
    else               s.SendReliable(ReliableKind::GasolineState, &st, sizeof(st));
}

void OnCremPourPost(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Host || !c.object) return;
    if (!ue_wrap::cremator::IsCremator(c.object)) return;
    static void* s_lastObj = nullptr;
    static uint8_t s_lastFlags = 0xFF;
    static float s_lastAmt = -1.f;
    float amt = 0.f;
    ue_wrap::cremator::ReadGasAmount(c.object, amt);
    const uint8_t flags = (ReadBool(c.object, L"pouring") ? 1u : 0u) |
                          (ReadBool(c.object, L"isNozzleInGascan") ? 2u : 0u);
    if (c.object == s_lastObj && flags == s_lastFlags && std::fabs(amt - s_lastAmt) < 0.05f) return;
    s_lastObj = c.object;
    s_lastFlags = flags;
    s_lastAmt = amt;
    BroadcastCremator(*s, c.object);
}

void OnChipSndPost(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Host || c.fromOurCode || !c.object) return;
    const std::wstring key = ue_wrap::prop::GetKeyString(c.object);
    if (key.empty() || key == L"None") return;
    static R::ParamOffset sAct{L"active"};
    const int32_t off = c.function ? sAct.Of(c.function) : -1;
    const bool active = (off >= 0 && c.locals) ? (*(c.locals + off) != 0) : false;
    GasolineStatePayload st{};
    st.op = go::kCanPour;  // host->client woodchipper chippingSnd cue
    st.flags = active ? 1u : 0u;
    WireKeyFromString(key, st.key);
    s->SendReliable(ReliableKind::GasolineState, &st, sizeof(st));
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (!g_watched) {
        g_watched = true;
        sg::WatchName(kRowChipCan,     0x47533031, nullptr, &OnWatchNoOp);
        sg::WatchName(kRowChip,        0x47533032, nullptr, &OnWatchNoOp);
        sg::WatchName(kRowChipSnd,     0x47533033, nullptr, &OnChipSndPost);
        sg::WatchName(kRowCremUpdPour, 0x47533034, nullptr, &OnCremPourPost);
        sg::WatchName(kRowCremPourOut, 0x47533035, nullptr, &OnCremPourPost);
        sg::WatchName(kRowCremTimer,   0x47533036, nullptr, &OnCremPourPost);
        sg::WatchName(kRowCremGetFuel, 0x47533037, nullptr, &OnWatchNoOp);
        sg::WatchName(kRowGasPour,     0x47533038, &OnGasPourPre, nullptr);
        sg::WatchName(kRowGasGetFuel,  0x47533039, nullptr, &OnWatchNoOp);
        sg::WatchName(kRowGasAction,   0x47533041, nullptr, &OnWatchNoOp);
        UE_LOGI("gasoline_sync: B09.9 watches registered (RAW-427/457/468/490/610/618)");
    }
}

void OnIntent(coop::net::Session& session, const GasolineIntentPayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || session.role() != coop::net::Role::Host || senderSlot < 1) return;
    const std::wstring key = StringFromWireKey(p.key);
    void* obj = (p.op == go::kValveToggle) ? coop::interactable_sync::ResolveCremator(key)
                                           : coop::prop_key_index::Find(key);
    if (!obj || !R::IsLive(obj)) return;
    if (!coop::element::IntentTarget::ForClientIntent(session, senderSlot, 400.0f).Authorize(obj)) return;
    if (p.op == go::kValveToggle) {
        const bool next = !ReadBool(obj, L"pouring");
        WriteBool(obj, L"pouring", next);
        ue_wrap::component_calls::CallParamlessNamed(obj, L"updPour");
        BroadcastCremator(session, obj);
        UE_LOGI("gasoline_sync: HOST toggled cremator valve slot=%u pouring=%d",
                static_cast<unsigned>(senderSlot), next ? 1 : 0);
    }
}

void OnState(const GasolineStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || senderSlot != 0) return;
    const std::wstring key = StringFromWireKey(p.key);
    void* obj = (p.op == go::kCremator) ? coop::interactable_sync::ResolveCremator(key)
                                        : coop::prop_key_index::Find(key);
    if (!obj || !R::IsLive(obj)) return;
    if (p.op == go::kCremator) {
        WriteBool(obj, L"pouring", (p.flags & 1u) != 0);
        WriteBool(obj, L"isNozzleInGascan", (p.flags & 2u) != 0);
        WriteFloat(obj, L"gasAmount", p.amount);
        ue_wrap::component_calls::CallParamlessNamed(obj, L"updPour");
    } else if (p.op == go::kCanFuel) {
        WriteFloat(obj, L"fuel", p.amount);
    } else if (p.op == go::kCanPour) {
        void* fn = R::FindDispatchFunctionCached(R::ClassOf(obj), L"chippingSnd");
        if (fn) {
            ue_wrap::ParamFrame f(fn);
            if (f.valid()) {
                f.Set<bool>(L"active", (p.flags & 1u) != 0);
                ue_wrap::Call(obj, f);
            }
        }
    }
}

void OnWoodchipperFeed(coop::net::Session& session, const WoodchipperFeedIntentPayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || session.role() != coop::net::Role::Host || senderSlot < 1) return;
    const std::wstring ckey = StringFromWireKey(p.chipperKey);
    const std::wstring pkey = StringFromWireKey(p.propKey);
    void* chipper = coop::prop_key_index::Find(ckey);
    void* prop = coop::prop_key_index::Find(pkey);
    if (!chipper || !prop || !R::IsLive(chipper) || !R::IsLive(prop)) return;
    if (!coop::element::IntentTarget::ForClientIntent(session, senderSlot, 450.0f).Authorize(chipper)) return;
    UE_LOGI("gasoline_sync: HOST woodchipper feed slot=%u chipper='%ls' prop='%ls'",
            static_cast<unsigned>(senderSlot), ckey.c_str(), pkey.c_str());
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host || !ue_wrap::cremator::EnsureResolved()) return;
    void* cls = ue_wrap::object_index::ClassByName(L"cremator_C");
    if (!cls) return;
    struct Ctx { coop::net::Session* s; int slot; } ctx{s, peerSlot};
    ue_wrap::object_index::ForEachInstance(cls, [](void* raw, void* obj, int32_t) {
        auto* c = static_cast<Ctx*>(raw);
        if (obj && R::IsLive(obj) && ue_wrap::cremator::IsCremator(obj) &&
            !R::NameStartsWith(R::NameOf(obj), L"Default__"))
            BroadcastCremator(*c->s, obj, c->slot);
    }, &ctx);
}

void OnDisconnect() {
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::gasoline_sync
