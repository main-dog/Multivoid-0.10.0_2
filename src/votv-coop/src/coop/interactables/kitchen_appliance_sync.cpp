// coop/interactables/kitchen_appliance_sync.cpp -- prop_miniOven_C & prop_bbq_C (RAW-187 [S1] / RAW-237).
#include "coop/interactables/kitchen_appliance_sync.h"

#include "coop/element/intent_authority.h"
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
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/facts/function_row.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>

namespace coop::kitchen_appliance_sync {
namespace {

namespace R  = ue_wrap::reflection;
namespace GT = ue_wrap::game_thread;
namespace sg = ue_wrap::script_gate;
namespace kk = coop::net::kitchen_kind;
namespace ko = coop::net::kitchen_op;
using coop::net::KitchenActionIntentPayload;
using coop::net::KitchenApplianceStatePayload;
using coop::net::ReliableKind;
using coop::net::WireKeyFromString;
using coop::net::StringFromWireKey;

UE_FACT_FN(kRowMiniAction, "kitchen_appliance_sync", L"prop_miniOven_C", L"actionOptionIndex", Declared);
UE_FACT_FN(kRowMiniTick,   "kitchen_appliance_sync", L"prop_miniOven_C", L"ReceiveTick",       Declared);
UE_FACT_FN(kRowBbqAction,  "kitchen_appliance_sync", L"prop_bbq_C",      L"actionOptionIndex", Declared);
UE_FACT_FN(kRowBbqIgnite,  "kitchen_appliance_sync", L"prop_bbq_C",      L"attemptIgnite",     Declared);
UE_FACT_FN(kRowBbqUsedOn,  "kitchen_appliance_sync", L"prop_bbq_C",      L"playerUsedOn",      Declared);
UE_FACT_FN(kRowBbqAddCoal, "kitchen_appliance_sync", L"prop_bbq_C",      L"addCoal",           Declared);
UE_FACT_FN(kRowBbqTick,    "kitchen_appliance_sync", L"prop_bbq_C",      L"ReceiveTick",       Declared);

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
std::chrono::steady_clock::time_point g_nextPoll{};
std::unordered_map<std::wstring, uint64_t> g_lastHash;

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
int32_t ReadInt(void* obj, const wchar_t* name, int32_t def = 0) {
    if (!obj) return def;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off < 0) return def;
    int32_t v = def;
    std::memcpy(&v, static_cast<const uint8_t*>(obj) + off, sizeof(v));
    return v;
}
void WriteInt(void* obj, const wchar_t* name, int32_t v) {
    if (!obj) return;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off >= 0) std::memcpy(static_cast<uint8_t*>(obj) + off, &v, sizeof(v));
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

sg::Verdict OnClientTickCancel(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode) return sg::Verdict::Run;
    return sg::Verdict::Cancel;
}

void SendIntent(coop::net::Session* s, uint8_t kind, uint8_t op, void* obj) {
    const std::wstring key = ue_wrap::prop::GetKeyString(obj);
    if (key.empty() || key == L"None") return;
    KitchenActionIntentPayload p{};
    p.kind = kind;
    p.op = op;
    WireKeyFromString(key, p.key);
    s->SendReliableToSlot(0, ReliableKind::KitchenActionIntent, &p, sizeof(p));
}

sg::Verdict OnMiniActionPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode || !c.object)
        return sg::Verdict::Run;
    const int32_t actOff = R::FindParamOffset(c.function, L"action");
    if (actOff >= 0 && c.locals && c.locals[actOff] != 4) return sg::Verdict::Run;
    if (ReadBool(c.object, L"input_temp")) {
        SendIntent(s, kk::kMiniOven, ko::kTemp, c.object);
        return sg::Verdict::Cancel;
    }
    if (ReadBool(c.object, L"input_switch")) {
        SendIntent(s, kk::kMiniOven, ko::kSwitch, c.object);
        return sg::Verdict::Cancel;
    }
    return sg::Verdict::Run;
}

sg::Verdict OnBbqActionPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode || !c.object)
        return sg::Verdict::Run;
    const int32_t actOff = R::FindParamOffset(c.function, L"action");
    const uint8_t act = (actOff >= 0 && c.locals) ? c.locals[actOff] : 0;
    if (act == 4) { SendIntent(s, kk::kGrill, ko::kExt, c.object); return sg::Verdict::Cancel; }
    if (act == 7) { SendIntent(s, kk::kGrill, ko::kTakeLid, c.object); return sg::Verdict::Cancel; }
    return sg::Verdict::Run;
}

sg::Verdict OnBbqIgnitePre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode || !c.object)
        return sg::Verdict::Run;
    SendIntent(s, kk::kGrill, ko::kIgnite, c.object);
    return sg::Verdict::Cancel;
}

sg::Verdict OnBbqUsedOnPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode || !c.object)
        return sg::Verdict::Run;
    SendIntent(s, kk::kGrill, ko::kPutLid, c.object);
    return sg::Verdict::Cancel;
}

sg::Verdict OnBbqAddCoalPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode || !c.object)
        return sg::Verdict::Run;
    SendIntent(s, kk::kGrill, ko::kAddCoal, c.object);
    return sg::Verdict::Cancel;
}

uint64_t DigestOf(const KitchenApplianceStatePayload& p) {
    uint64_t h = static_cast<uint64_t>(p.flags) | (static_cast<uint64_t>(static_cast<uint8_t>(p.mode)) << 8)
               | (static_cast<uint64_t>(static_cast<uint8_t>(p.coals)) << 16)
               | (static_cast<uint64_t>(static_cast<int>(p.power * 20.f) & 0xFFFF) << 24);
    return h;
}

void BroadcastClass(coop::net::Session& s, uint8_t kind, const wchar_t* clsName, int onlySlot, bool force) {
    void* cls = ue_wrap::object_index::ClassByName(clsName);
    if (!cls) return;
    struct Ctx { coop::net::Session* s; uint8_t kind; int slot; bool force; } ctx{&s, kind, onlySlot, force};
    ue_wrap::object_index::ForEachInstance(cls, [](void* raw, void* obj, int32_t) {
        auto* c = static_cast<Ctx*>(raw);
        if (!obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
        const std::wstring key = ue_wrap::prop::GetKeyString(obj);
        if (key.empty() || key == L"None") return;
        KitchenApplianceStatePayload p{};
        p.kind = c->kind;
        WireKeyFromString(key, p.key);
        if (c->kind == kk::kMiniOven) {
            p.flags = (ReadBool(obj, L"active") ? 1u : 0u) | (ReadBool(obj, L"cordPowered") ? 2u : 0u);
            p.mode = static_cast<int8_t>(std::clamp(ReadInt(obj, L"mode", 0), 0, 4));
            p.power = ReadFloat(obj, L"power_0", 0.f);
        } else {
            p.flags = (ReadBool(obj, L"active") ? 1u : 0u) | (ReadBool(obj, L"hasLid") ? 2u : 0u);
            p.coals = static_cast<int8_t>(std::clamp(ReadInt(obj, L"coals", 0), 0, 16));
        }
        const uint64_t d = DigestOf(p);
        const std::wstring dk = (c->kind == kk::kMiniOven ? L"mo:" : L"bq:") + key;
        if (!c->force && g_lastHash.count(dk) && g_lastHash[dk] == d) return;
        g_lastHash[dk] = d;
        if (c->slot >= 0) c->s->SendReliableToSlot(c->slot, ReliableKind::KitchenApplianceState, &p, sizeof(p));
        else              c->s->SendReliable(ReliableKind::KitchenApplianceState, &p, sizeof(p));
    }, &ctx);
}

void EnsureWatched() {
    if (g_watched) return;
    g_watched = true;
    sg::WatchName(kRowMiniAction, 0x4B414D41, &OnMiniActionPre, nullptr);
    sg::WatchName(kRowMiniTick,   0x4B414D54, &OnClientTickCancel, nullptr);
    sg::WatchName(kRowBbqAction,  0x4B414241, &OnBbqActionPre, nullptr);
    sg::WatchName(kRowBbqIgnite,  0x4B414249, &OnBbqIgnitePre, nullptr);
    sg::WatchName(kRowBbqUsedOn,  0x4B414255, &OnBbqUsedOnPre, nullptr);
    sg::WatchName(kRowBbqAddCoal, 0x4B414243, &OnBbqAddCoalPre, nullptr);
    sg::WatchName(kRowBbqTick,    0x4B414254, &OnClientTickCancel, nullptr);
    UE_LOGI("kitchen_appliance: B09.6 mini-oven & grill watches registered");
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    EnsureWatched();
}

void Tick(coop::net::Session& session) {
    if (!GT::IsGameThread() || !session.connected() || session.role() != coop::net::Role::Host) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < g_nextPoll) return;
    g_nextPoll = now + std::chrono::milliseconds(500);
    BroadcastClass(session, kk::kMiniOven, L"prop_miniOven_C", -1, false);
    BroadcastClass(session, kk::kGrill,    L"prop_bbq_C",      -1, false);
}

void OnIntent(coop::net::Session& session, const KitchenActionIntentPayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || session.role() != coop::net::Role::Host || senderSlot < 1) return;
    const std::wstring key = StringFromWireKey(p.key);
    void* obj = coop::prop_key_index::Find(key);
    if (!obj || !R::IsLive(obj)) return;
    const auto auth = coop::element::IntentTarget::ForClientIntent(session, senderSlot, 400.0f).Authorize(obj);
    if (!auth) return;

    if (p.kind == kk::kMiniOven) {
        if (p.op == ko::kTemp) {
            const int32_t m = (ReadInt(obj, L"mode", 0) + 1) % 5;
            WriteInt(obj, L"mode", m);
            ue_wrap::component_calls::CallParamlessNamed(obj, L"upd");
        } else if (p.op == ko::kSwitch) {
            WriteBool(obj, L"active", !ReadBool(obj, L"active"));
            ue_wrap::component_calls::CallParamlessNamed(obj, L"upd");
        }
    } else if (p.kind == kk::kGrill) {
        if (p.op == ko::kIgnite) {
            if (ReadInt(obj, L"coals", 0) > 0 && !ReadBool(obj, L"active")) {
                if (const auto fn = ue_wrap::facts::Resolve(kRowBbqIgnite)) {
                    ue_wrap::ParamFrame f(fn.Fn());
                    if (f.valid()) ue_wrap::Call(obj, f);
                }
            }
        } else if (p.op == ko::kExt) {
            WriteBool(obj, L"active", false);
            ue_wrap::component_calls::CallParamlessNamed(obj, L"upd");
        } else if (p.op == ko::kAddCoal) {
            if (const auto fn = ue_wrap::facts::Resolve(kRowBbqAddCoal)) {
                ue_wrap::ParamFrame f(fn.Fn());
                if (f.valid()) ue_wrap::Call(obj, f);
            }
        }
    }
    g_nextPoll = {};
}

void OnState(const KitchenApplianceStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || senderSlot != 0) return;
    const std::wstring key = StringFromWireKey(p.key);
    void* obj = coop::prop_key_index::Find(key);
    if (!obj || !R::IsLive(obj)) return;
    if (p.kind == kk::kMiniOven) {
        WriteBool(obj, L"active", (p.flags & 1u) != 0);
        WriteBool(obj, L"cordPowered", (p.flags & 2u) != 0);
        WriteInt(obj, L"mode", p.mode);
        WriteFloat(obj, L"power_0", p.power);
        ue_wrap::component_calls::CallParamlessNamed(obj, L"upd");
    } else if (p.kind == kk::kGrill) {
        WriteBool(obj, L"active", (p.flags & 1u) != 0);
        WriteBool(obj, L"hasLid", (p.flags & 2u) != 0);
        WriteInt(obj, L"coals", p.coals);
        ue_wrap::component_calls::CallParamlessNamed(obj, L"upd");
        ue_wrap::component_calls::CallParamlessNamed(obj, L"updLid");
    }
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    BroadcastClass(*s, kk::kMiniOven, L"prop_miniOven_C", peerSlot, true);
    BroadcastClass(*s, kk::kGrill,    L"prop_bbq_C",      peerSlot, true);
}

void OnWorldChange() { g_lastHash.clear(); }

void OnDisconnect() {
    g_lastHash.clear();
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::kitchen_appliance_sync
