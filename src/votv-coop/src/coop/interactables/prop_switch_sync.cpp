// coop/interactables/prop_switch_sync.cpp -- B09.8 prop switches + click cue (RAW-463/467).
#include "coop/interactables/prop_switch_sync.h"

#include "coop/element/intent_authority.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/player/hand_item.h"
#include "coop/props/prop_key_index.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/component_calls.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <string>
#include <unordered_map>

namespace coop::prop_switch_sync {
namespace {

namespace sg = ue_wrap::script_gate;
namespace GT = ue_wrap::game_thread;
namespace R  = ue_wrap::reflection;
using coop::net::PropSwitchIntentPayload;
using coop::net::PropSwitchStatePayload;
using coop::net::ReliableKind;
using coop::net::WireKeyFromString;
using coop::net::StringFromWireKey;

UE_FACT_FN(kRowDeskLamp,     "prop_switch_sync", L"prop_deskLamp_C",      L"actionOptionIndex", Declared);
UE_FACT_FN(kRowFloorLamp,    "prop_switch_sync", L"prop_floorLamp_C",     L"actionOptionIndex", Declared);
UE_FACT_FN(kRowLamp,         "prop_switch_sync", L"prop_lamp_C",          L"actionOptionIndex", Declared);
UE_FACT_FN(kRowWallLight1,   "prop_switch_sync", L"prop_lightIntWall1_C", L"actionOptionIndex", Declared);
UE_FACT_FN(kRowSpotAction,   "prop_switch_sync", L"prop_spotlightHead_C", L"actionOptionIndex", Declared);
UE_FACT_FN(kRowSpotToggle,   "prop_switch_sync", L"prop_spotlightHead_C", L"toggleLight",       Declared);
UE_FACT_FN(kRowCookingPad,   "prop_switch_sync", L"prop_cookingPad_C",    L"actionOptionIndex", Declared);
UE_FACT_FN(kRowHeater,       "prop_switch_sync", L"prop_heater_C",        L"actionOptionIndex", Declared);

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
std::unordered_map<std::wstring, uint8_t> g_states;

bool ReadOn(void* obj) {
    int32_t off = -1; uint8_t mask = 0;
    if (!obj) return false;
    if (R::FindBoolProperty(R::ClassOf(obj), L"active", off, mask) ||
        R::FindBoolProperty(R::ClassOf(obj), L"on", off, mask) ||
        R::FindBoolProperty(R::ClassOf(obj), L"isOn", off, mask)) {
        return (*(static_cast<const uint8_t*>(obj) + off) & mask) != 0;
    }
    return false;
}

void WriteOn(void* obj, bool on) {
    int32_t off = -1; uint8_t mask = 0;
    if (!obj) return;
    if (R::FindBoolProperty(R::ClassOf(obj), L"active", off, mask) ||
        R::FindBoolProperty(R::ClassOf(obj), L"on", off, mask) ||
        R::FindBoolProperty(R::ClassOf(obj), L"isOn", off, mask)) {
        uint8_t& b = *(static_cast<uint8_t*>(obj) + off);
        b = on ? static_cast<uint8_t>(b | mask) : static_cast<uint8_t>(b & ~mask);
    }
}

void OnSwitchPost(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || c.fromOurCode || !c.object) return;
    const std::wstring key = ue_wrap::prop::GetKeyString(c.object);
    if (key.empty() || key == L"None") return;
    const uint8_t on = ReadOn(c.object) ? 1u : 0u;
    if (s->role() == coop::net::Role::Host) {
        g_states[key] = on;
        PropSwitchStatePayload st{};
        WireKeyFromString(key, st.key);
        st.state = on;
        st.playClick = 1;
        s->SendReliable(ReliableKind::PropSwitchState, &st, sizeof(st));
    } else {
        PropSwitchIntentPayload p{};
        WireKeyFromString(key, p.key);
        p.desired = on;
        s->SendReliableToSlot(0, ReliableKind::PropSwitchIntent, &p, sizeof(p));
    }
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (!g_watched) {
        g_watched = true;
        sg::WatchName(kRowDeskLamp,   0x50533031, nullptr, &OnSwitchPost);
        sg::WatchName(kRowFloorLamp,  0x50533032, nullptr, &OnSwitchPost);
        sg::WatchName(kRowLamp,       0x50533033, nullptr, &OnSwitchPost);
        sg::WatchName(kRowWallLight1, 0x50533034, nullptr, &OnSwitchPost);
        sg::WatchName(kRowSpotAction, 0x50533035, nullptr, &OnSwitchPost);
        sg::WatchName(kRowSpotToggle, 0x50533036, nullptr, &OnSwitchPost);
        sg::WatchName(kRowCookingPad, 0x50533037, nullptr, &OnSwitchPost);
        sg::WatchName(kRowHeater,     0x50533038, nullptr, &OnSwitchPost);
        UE_LOGI("prop_switch: B09.8 watches registered (RAW-463/467)");
    }
}

void OnIntent(coop::net::Session& session, const PropSwitchIntentPayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || session.role() != coop::net::Role::Host || senderSlot < 1) return;
    const std::wstring key = StringFromWireKey(p.key);
    void* obj = coop::prop_key_index::Find(key);
    if (!obj || !R::IsLive(obj)) return;
    // RAW-150 / RAW-231: a sender holding a TV remote may trigger its linked switch from anywhere.
    const bool holdingRemote = coop::hand_item::HeldClassIsOrDescendant(senderSlot, L"prop_tvremote_C");
    const float reachCm = holdingRemote ? 100000.0f : 400.0f;
    if (!coop::element::IntentTarget::ForClientIntent(session, senderSlot, reachCm).Authorize(obj)) return;
    const bool next = (p.desired == 2) ? !ReadOn(obj) : (p.desired != 0);
    WriteOn(obj, next);
    ue_wrap::component_calls::CallParamlessNamed(obj, L"upd");
    g_states[key] = next ? 1u : 0u;
    PropSwitchStatePayload st{};
    st.key = p.key;
    st.state = next ? 1u : 0u;
    st.playClick = 1;
    session.SendReliable(ReliableKind::PropSwitchState, &st, sizeof(st));
}

void OnState(const PropSwitchStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || senderSlot != 0) return;
    const std::wstring key = StringFromWireKey(p.key);
    void* obj = coop::prop_key_index::Find(key);
    if (!obj || !R::IsLive(obj)) return;
    WriteOn(obj, p.state != 0);
    ue_wrap::component_calls::CallParamlessNamed(obj, L"upd");
    g_states[key] = p.state ? 1u : 0u;
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    for (const auto& [k, v] : g_states) {
        PropSwitchStatePayload st{};
        WireKeyFromString(k, st.key);
        st.state = v;
        st.playClick = 0;  // silent join replay
        s->SendReliableToSlot(peerSlot, ReliableKind::PropSwitchState, &st, sizeof(st));
    }
}

void OnDisconnect() {
    g_states.clear();
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::prop_switch_sync
