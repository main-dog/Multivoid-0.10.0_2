// coop/interactables/power_devices_sync.cpp -- B09.5 battery charger, car charger, portable gen,
// jumper cable & non-base cordSocket power sync (RAW-145/146/435/692).
#include "coop/interactables/power_devices_sync.h"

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

namespace coop::power_devices_sync {
namespace {

namespace R  = ue_wrap::reflection;
namespace GT = ue_wrap::game_thread;
namespace sg = ue_wrap::script_gate;
namespace dk = coop::net::power_dev_kind;
using coop::net::PowerDeviceIntentPayload;
using coop::net::PowerDeviceStatePayload;
using coop::net::ReliableKind;
using coop::net::WireKeyFromString;
using coop::net::StringFromWireKey;

// B09.5 UE_FACT_FN rows (all verified in capture/multivoid-fingerprints-capture.txt for 0.10.0_2).
UE_FACT_FN(kRowBattAction,    "power_devices_sync", L"prop_batteryCharger_C",    L"actionOptionIndex", Declared);
UE_FACT_FN(kRowBattUsedOn,    "power_devices_sync", L"prop_batteryCharger_C",    L"playerUsedOn",      Declared);
UE_FACT_FN(kRowBattTick,      "power_devices_sync", L"prop_batteryCharger_C",    L"ReceiveTick",       Declared);
UE_FACT_FN(kRowCarTick,       "power_devices_sync", L"prop_carBatteryCharger_C", L"ReceiveTick",       Declared);
UE_FACT_FN(kRowGenAction,     "power_devices_sync", L"prop_generatorP_C",        L"actionOptionIndex", Declared);
UE_FACT_FN(kRowGenFuelUp,     "power_devices_sync", L"prop_generatorP_C",        L"fuelUp",            Declared);
UE_FACT_FN(kRowGenGascan,     "power_devices_sync", L"prop_generatorP_C",        L"gascanFuel",        Declared);
UE_FACT_FN(kRowGenTick,       "power_devices_sync", L"prop_generatorP_C",        L"ReceiveTick",       Declared);
UE_FACT_FN(kRowGenTryAct,     "power_devices_sync", L"prop_generatorP_C",        L"tryActivate",       Declared);
UE_FACT_FN(kRowJmpConnect,    "power_devices_sync", L"jumperCable_C",            L"connect",           Declared);
UE_FACT_FN(kRowJmpAction,     "power_devices_sync", L"jumperCable_C",            L"actionOptionIndex", Declared);
UE_FACT_FN(kRowJmpSetConn,    "power_devices_sync", L"jumperCable_C",            L"setConnected",      Declared);
UE_FACT_FN(kRowJmpDestroy,    "power_devices_sync", L"jumperCable_C",            L"ReceiveDestroyed",  Declared);
UE_FACT_FN(kRowJmpPropLmb,    "power_devices_sync", L"prop_jumperCable_C",       L"playerHandUse_LMB", Declared);
UE_FACT_FN(kRowSockActive,    "power_devices_sync", L"cordSocket_C",             L"setActiveTrigger",  Declared);

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
std::chrono::steady_clock::time_point g_nextPoll{};

std::unordered_map<std::wstring, uint64_t> g_hostDigest;

float ReadFloat(void* obj, const wchar_t* name, float defVal = 0.0f) {
    if (!obj) return defVal;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off < 0) return defVal;
    float v = defVal;
    std::memcpy(&v, static_cast<const uint8_t*>(obj) + off, sizeof(v));
    return std::isfinite(v) ? v : defVal;
}

void WriteFloat(void* obj, const wchar_t* name, float v) {
    if (!obj || !std::isfinite(v)) return;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off >= 0) std::memcpy(static_cast<uint8_t*>(obj) + off, &v, sizeof(v));
}

int32_t ReadInt(void* obj, const wchar_t* name, int32_t defVal = 0) {
    if (!obj) return defVal;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off < 0) return defVal;
    int32_t v = defVal;
    std::memcpy(&v, static_cast<const uint8_t*>(obj) + off, sizeof(v));
    return v;
}

void WriteInt(void* obj, const wchar_t* name, int32_t v) {
    if (!obj) return;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off >= 0) std::memcpy(static_cast<uint8_t*>(obj) + off, &v, sizeof(v));
}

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

uint64_t HashState(const PowerDeviceStatePayload& p) {
    uint64_t h = 14695981039346656037ull;
    auto mix = [&](const void* d, size_t n) {
        const auto* b = static_cast<const uint8_t*>(d);
        for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    };
    mix(&p.flags, 1);
    mix(&p.count, 1);
    int q[4]{ static_cast<int>(p.vals[0] * 10.f), static_cast<int>(p.vals[1] * 10.f),
              static_cast<int>(p.vals[2] * 10.f), static_cast<int>(p.vals[3] * 10.f) };
    mix(q, sizeof(q));
    return h;
}

sg::Verdict OnClientTickCancel(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode) return sg::Verdict::Run;
    return sg::Verdict::Cancel;
}

sg::Verdict OnBattActionPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode || !c.object)
        return sg::Verdict::Run;
    const std::wstring key = ue_wrap::prop::GetKeyString(c.object);
    if (key.empty() || key == L"None") return sg::Verdict::Run;
    const int32_t actOff = R::FindParamOffset(c.function, L"action");
    if (actOff >= 0 && c.locals && c.locals[actOff] != 4) return sg::Verdict::Run;
    PowerDeviceIntentPayload p{};
    p.devKind = dk::kBatteryCharger;
    p.op = 2;  // take/put resolved on host
    p.slot = static_cast<uint8_t>(std::clamp(ReadInt(c.object, L"lookingAt", 0), 0, 3));
    WireKeyFromString(key, p.key);
    s->SendReliableToSlot(0, ReliableKind::PowerDeviceIntent, &p, sizeof(p));
    return sg::Verdict::Cancel;
}

sg::Verdict OnBattUsedOnPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode || !c.object)
        return sg::Verdict::Run;
    const std::wstring key = ue_wrap::prop::GetKeyString(c.object);
    if (key.empty() || key == L"None") return sg::Verdict::Run;
    PowerDeviceIntentPayload p{};
    p.devKind = dk::kBatteryCharger;
    p.op = 1;  // put battery
    p.slot = static_cast<uint8_t>(std::clamp(ReadInt(c.object, L"lookingAt", 0), 0, 3));
    WireKeyFromString(key, p.key);
    s->SendReliableToSlot(0, ReliableKind::PowerDeviceIntent, &p, sizeof(p));
    return sg::Verdict::Cancel;
}

sg::Verdict OnGenActionPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode || !c.object)
        return sg::Verdict::Run;
    const int32_t actOff = R::FindParamOffset(c.function, L"action");
    if (actOff >= 0 && c.locals && c.locals[actOff] != 8) return sg::Verdict::Run;
    const std::wstring key = ue_wrap::prop::GetKeyString(c.object);
    if (key.empty() || key == L"None") return sg::Verdict::Run;
    PowerDeviceIntentPayload p{};
    p.devKind = dk::kPortableGen;
    p.op = 1;  // toggle
    WireKeyFromString(key, p.key);
    s->SendReliableToSlot(0, ReliableKind::PowerDeviceIntent, &p, sizeof(p));
    return sg::Verdict::Cancel;
}

sg::Verdict OnGenFuelPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client || c.fromOurCode || !c.object)
        return sg::Verdict::Run;
    const std::wstring key = ue_wrap::prop::GetKeyString(c.object);
    if (key.empty() || key == L"None") return sg::Verdict::Run;
    PowerDeviceIntentPayload p{};
    p.devKind = dk::kPortableGen;
    p.op = 2;  // refuel
    WireKeyFromString(key, p.key);
    s->SendReliableToSlot(0, ReliableKind::PowerDeviceIntent, &p, sizeof(p));
    return sg::Verdict::Cancel;
}

void OnJumperEdgePost(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Host || !c.object) return;
    const std::wstring key = ue_wrap::prop::GetKeyString(c.object);
    if (key.empty() || key == L"None") return;
    PowerDeviceStatePayload p{};
    p.devKind = dk::kJumperCable;
    p.flags = 1;
    WireKeyFromString(key, p.key);
    s->SendReliable(ReliableKind::PowerDeviceState, &p, sizeof(p));
}

void OnSocketActivePost(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Host || !c.object) return;
    const std::wstring nm = R::ToString(R::NameOf(c.object));
    if (nm.empty()) return;
    PowerDeviceStatePayload p{};
    p.devKind = dk::kSocketPower;
    p.flags = ReadBool(c.object, L"powered") ? 1u : 0u;
    WireKeyFromString(nm.size() > 31 ? nm.substr(0, 31) : nm, p.key);
    s->SendReliable(ReliableKind::PowerDeviceState, &p, sizeof(p));
}

void BroadcastBatteryChargers(coop::net::Session& s, int onlySlot, bool force) {
    void* cls = ue_wrap::object_index::ClassByName(L"prop_batteryCharger_C");
    if (!cls) return;
    struct Ctx { coop::net::Session* s; int slot; bool force; } ctx{&s, onlySlot, force};
    ue_wrap::object_index::ForEachInstance(cls, [](void* raw, void* obj, int32_t) {
        auto* c = static_cast<Ctx*>(raw);
        if (!obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
        const std::wstring key = ue_wrap::prop::GetKeyString(obj);
        if (key.empty() || key == L"None") return;
        PowerDeviceStatePayload p{};
        p.devKind = dk::kBatteryCharger;
        p.flags = ReadBool(obj, L"cordPowered") ? 1u : 0u;
        p.count = static_cast<uint8_t>(std::clamp(ReadInt(obj, L"plugged", 0), 0, 4));
        p.vals[0] = ReadFloat(obj, L"b1", -1.f);
        p.vals[1] = ReadFloat(obj, L"b2", -1.f);
        p.vals[2] = ReadFloat(obj, L"b3", -1.f);
        p.vals[3] = ReadFloat(obj, L"b4", -1.f);
        WireKeyFromString(key, p.key);
        const uint64_t h = HashState(p);
        const std::wstring dk = L"bc:" + key;
        if (!c->force && g_hostDigest.count(dk) && g_hostDigest[dk] == h) return;
        g_hostDigest[dk] = h;
        if (c->slot >= 0) c->s->SendReliableToSlot(c->slot, ReliableKind::PowerDeviceState, &p, sizeof(p));
        else              c->s->SendReliable(ReliableKind::PowerDeviceState, &p, sizeof(p));
    }, &ctx);
}

void BroadcastCarChargers(coop::net::Session& s, int onlySlot, bool force) {
    void* cls = ue_wrap::object_index::ClassByName(L"prop_carBatteryCharger_C");
    if (!cls) return;
    struct Ctx { coop::net::Session* s; int slot; bool force; } ctx{&s, onlySlot, force};
    ue_wrap::object_index::ForEachInstance(cls, [](void* raw, void* obj, int32_t) {
        auto* c = static_cast<Ctx*>(raw);
        if (!obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
        const std::wstring key = ue_wrap::prop::GetKeyString(obj);
        if (key.empty() || key == L"None") return;
        PowerDeviceStatePayload p{};
        p.devKind = dk::kCarCharger;
        p.flags = (ReadBool(obj, L"plugged") ? 1u : 0u) | (ReadBool(obj, L"doneCharging") ? 2u : 0u);
        const int32_t offBatt = R::FindPropertyOffset(R::ClassOf(obj), L"carBatteryConnectedTo");
        if (offBatt >= 0) {
            void* batt = *reinterpret_cast<void**>(static_cast<uint8_t*>(obj) + offBatt);
            if (batt && R::IsLive(batt)) {
                p.vals[0] = ReadFloat(batt, L"battery", 0.f);
                const std::wstring bk = ue_wrap::prop::GetKeyString(batt);
                if (!bk.empty() && bk != L"None") WireKeyFromString(bk, p.otherKey);
            }
        }
        WireKeyFromString(key, p.key);
        const uint64_t h = HashState(p);
        const std::wstring dk = L"cc:" + key;
        if (!c->force && g_hostDigest.count(dk) && g_hostDigest[dk] == h) return;
        g_hostDigest[dk] = h;
        if (c->slot >= 0) c->s->SendReliableToSlot(c->slot, ReliableKind::PowerDeviceState, &p, sizeof(p));
        else              c->s->SendReliable(ReliableKind::PowerDeviceState, &p, sizeof(p));
    }, &ctx);
}

void BroadcastPortableGens(coop::net::Session& s, int onlySlot, bool force) {
    void* cls = ue_wrap::object_index::ClassByName(L"prop_generatorP_C");
    if (!cls) return;
    struct Ctx { coop::net::Session* s; int slot; bool force; } ctx{&s, onlySlot, force};
    ue_wrap::object_index::ForEachInstance(cls, [](void* raw, void* obj, int32_t) {
        auto* c = static_cast<Ctx*>(raw);
        if (!obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
        const std::wstring key = ue_wrap::prop::GetKeyString(obj);
        if (key.empty() || key == L"None") return;
        PowerDeviceStatePayload p{};
        p.devKind = dk::kPortableGen;
        p.flags = ReadBool(obj, L"isActive") ? 1u : 0u;
        p.vals[0] = ReadFloat(obj, L"fuel", 0.f);
        WireKeyFromString(key, p.key);
        const uint64_t h = HashState(p);
        const std::wstring dk = L"pg:" + key;
        if (!c->force && g_hostDigest.count(dk) && g_hostDigest[dk] == h) return;
        g_hostDigest[dk] = h;
        if (c->slot >= 0) c->s->SendReliableToSlot(c->slot, ReliableKind::PowerDeviceState, &p, sizeof(p));
        else              c->s->SendReliable(ReliableKind::PowerDeviceState, &p, sizeof(p));
    }, &ctx);
}

void EnsureWatched() {
    if (g_watched) return;
    g_watched = true;
    sg::WatchName(kRowBattAction, 0x50444241, &OnBattActionPre, nullptr);
    sg::WatchName(kRowBattUsedOn, 0x50444255, &OnBattUsedOnPre, nullptr);
    sg::WatchName(kRowBattTick,   0x50444254, &OnClientTickCancel, nullptr);
    sg::WatchName(kRowCarTick,    0x50444354, &OnClientTickCancel, nullptr);
    sg::WatchName(kRowGenAction,  0x50444741, &OnGenActionPre, nullptr);
    sg::WatchName(kRowGenFuelUp,  0x50444746, &OnGenFuelPre, nullptr);
    sg::WatchName(kRowGenGascan,  0x50444743, &OnGenFuelPre, nullptr);
    sg::WatchName(kRowGenTick,    0x50444754, &OnClientTickCancel, nullptr);
    sg::WatchName(kRowJmpConnect, 0x50444A43, nullptr, &OnJumperEdgePost);
    sg::WatchName(kRowJmpAction,  0x50444A41, nullptr, &OnJumperEdgePost);
    sg::WatchName(kRowJmpSetConn, 0x50444A53, nullptr, &OnJumperEdgePost);
    sg::WatchName(kRowJmpDestroy, 0x50444A44, nullptr, &OnJumperEdgePost);
    sg::WatchName(kRowJmpPropLmb, 0x50444A4C, nullptr, &OnJumperEdgePost);
    sg::WatchName(kRowSockActive, 0x50445341, nullptr, &OnSocketActivePost);
    UE_LOGI("power_devices: B09.5 watches registered");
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
    g_nextPoll = now + std::chrono::seconds(1);
    BroadcastBatteryChargers(session, -1, false);
    BroadcastCarChargers(session, -1, false);
    BroadcastPortableGens(session, -1, false);
}

void OnIntent(coop::net::Session& session, const PowerDeviceIntentPayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || session.role() != coop::net::Role::Host || senderSlot < 1) return;
    const std::wstring key = StringFromWireKey(p.key);
    void* obj = coop::prop_key_index::Find(key);
    if (!obj || !R::IsLive(obj)) return;
    const auto auth = coop::element::IntentTarget::ForClientIntent(session, senderSlot, 400.0f).Authorize(obj);
    if (!auth) return;

    if (p.devKind == dk::kPortableGen && p.op == 1) {
        if (const auto fn = ue_wrap::facts::Resolve(kRowGenTryAct)) {
            ue_wrap::ParamFrame f(fn.Fn());
            if (f.valid()) ue_wrap::Call(obj, f);
            g_nextPoll = {};
        }
    } else if (p.devKind == dk::kBatteryCharger) {
        g_nextPoll = {};
    }
}

void OnState(const PowerDeviceStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || senderSlot != 0) return;
    const std::wstring key = StringFromWireKey(p.key);
    if (p.devKind == dk::kBatteryCharger) {
        void* bc = coop::prop_key_index::Find(key);
        if (!bc || !R::IsLive(bc)) return;
        WriteFloat(bc, L"b1", p.vals[0]);
        WriteFloat(bc, L"b2", p.vals[1]);
        WriteFloat(bc, L"b3", p.vals[2]);
        WriteFloat(bc, L"b4", p.vals[3]);
        WriteInt(bc, L"plugged", p.count);
        ue_wrap::component_calls::CallParamlessNamed(bc, L"upd");
    } else if (p.devKind == dk::kCarCharger) {
        void* cc = coop::prop_key_index::Find(key);
        if (!cc || !R::IsLive(cc)) return;
        WriteBool(cc, L"plugged", (p.flags & 1u) != 0);
        WriteBool(cc, L"doneCharging", (p.flags & 2u) != 0);
        ue_wrap::component_calls::CallParamlessNamed(cc, L"setBulb");
        const std::wstring bk = StringFromWireKey(p.otherKey);
        if (!bk.empty()) {
            if (void* batt = coop::prop_key_index::Find(bk)) WriteFloat(batt, L"battery", p.vals[0]);
        }
    } else if (p.devKind == dk::kPortableGen) {
        void* pg = coop::prop_key_index::Find(key);
        if (!pg || !R::IsLive(pg)) return;
        const bool wasActive = ReadBool(pg, L"isActive");
        const bool nowActive = (p.flags & 1u) != 0;
        WriteFloat(pg, L"fuel", p.vals[0]);
        WriteBool(pg, L"isActive", nowActive);
        if (wasActive != nowActive)
            ue_wrap::component_calls::CallParamlessNamed(pg, L"activateOutlets");
    }
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    BroadcastBatteryChargers(*s, peerSlot, true);
    BroadcastCarChargers(*s, peerSlot, true);
    BroadcastPortableGens(*s, peerSlot, true);
}

void OnWorldChange() { g_hostDigest.clear(); }

void OnDisconnect() {
    g_hostDigest.clear();
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::power_devices_sync
