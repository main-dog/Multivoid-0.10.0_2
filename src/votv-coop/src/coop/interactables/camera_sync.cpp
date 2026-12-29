// coop/interactables/camera_sync.cpp -- B09.8 security camera watch/aim/rename/TV bind (RAW-148 [S1] / RAW-622).
#include "coop/interactables/camera_sync.h"

#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/props/prop_key_index.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/component_calls.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/devices/security_camera.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>

namespace coop::camera_sync {
namespace {

namespace sg = ue_wrap::script_gate;
namespace GT = ue_wrap::game_thread;
namespace R  = ue_wrap::reflection;
namespace co = coop::net::cam_sync_op;
using coop::net::CameraSyncIntentPayload;
using coop::net::CameraSyncStatePayload;
using coop::net::ReliableKind;
using coop::net::WireKeyFromString;
using coop::net::StringFromWireKey;

UE_FACT_FN(kRowCamSetAngle, "camera_sync", L"prop_camera_bad_C", L"setAngle", Declared);
UE_FACT_FN(kRowCamAddAngle, "camera_sync", L"prop_camera_bad_C", L"addAngle", Declared);
UE_FACT_FN(kRowCamSetRot,   "camera_sync", L"prop_camera_bad_C", L"setRot",   Declared);
UE_FACT_FN(kRowLapSetCam,   "camera_sync", L"ui_laptop_C",       L"setCam",   Declared);
UE_FACT_FN(kRowLapGenCams,  "camera_sync", L"ui_laptop_C",       L"genCams",  Declared);
UE_FACT_FN(kRowLapUpdCam,   "camera_sync", L"ui_laptop_C",       L"updCam",   Declared);
UE_FACT_FN(kRowSliderX,     "camera_sync", L"ui_laptop_C",       L"BndEvt__slider_camX_K2Node_ComponentBoundEvent_14_OnFloatValueChangedEvent__DelegateSignature", Declared);
UE_FACT_FN(kRowSliderY,     "camera_sync", L"ui_laptop_C",       L"BndEvt__slider_camY_K2Node_ComponentBoundEvent_13_OnFloatValueChangedEvent__DelegateSignature", Declared);
UE_FACT_FN(kRowSliderZ,     "camera_sync", L"ui_laptop_C",       L"BndEvt__slider_camZ_K2Node_ComponentBoundEvent_15_OnFloatValueChangedEvent__DelegateSignature", Declared);
UE_FACT_FN(kRowCamRename,   "camera_sync", L"uicomp_camslot_C",  L"BndEvt__umg_camslot_EditableTextBox_342_K2Node_ComponentBoundEvent_2_OnEditableTextBoxCommittedEvent__DelegateSignature", Declared);
UE_FACT_FN(kRowTvBindCam,   "camera_sync", L"prop_tv2_C",        L"bindCamera",    Declared);
UE_FACT_FN(kRowTvSetSec,    "camera_sync", L"prop_tv2_C",        L"setAsSecurity", Declared);

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
std::unordered_map<std::wstring, uint8_t> g_viewers;  // camKey -> bitmask of viewer slots
std::unordered_map<std::wstring, std::string> g_names;
std::wstring g_localWatchedKey;

float ReadFloat(void* obj, const wchar_t* name, float def = 0.f) {
    if (!obj) return def;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off < 0) return def;
    float v = def;
    std::memcpy(&v, static_cast<const uint8_t*>(obj) + off, sizeof(v));
    return std::isfinite(v) ? v : def;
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

void ApplyWatchSpec(void* cam, bool watched) {
    if (!cam || !R::IsLive(cam)) return;
    WriteBool(cam, L"spec", watched);
    ue_wrap::security_camera::CallUpd(cam);
}

void ApplyAim(void* cam, float rx, float ry, float zoom) {
    if (!cam || !R::IsLive(cam)) return;
    if (!std::isfinite(rx) || !std::isfinite(ry) || !std::isfinite(zoom)) return;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(cam), L"setAngle");
    if (!fn) return;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return;
    f.Set<float>(L"rot_x", rx);
    f.Set<float>(L"rot_y", ry);
    f.Set<float>(L"zoom", zoom);
    ue_wrap::Call(cam, f);
}

void ApplyTvSecurity(void* tv, bool isSec) {
    if (!tv || !R::IsLive(tv)) return;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(tv), L"setAsSecurity");
    if (!fn) return;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return;
    f.Set<bool>(L"isSecurity", isSec);
    ue_wrap::Call(tv, f);
}

void OnCamNoOpPost(const sg::Call&) {}

void BroadcastWatch(coop::net::Session& s, const std::wstring& key, uint8_t mask) {
    CameraSyncStatePayload p{};
    p.op = co::kWatch;
    p.flag = mask != 0 ? 1u : 0u;
    WireKeyFromString(key, p.key);
    s.SendReliable(ReliableKind::CameraSyncState, &p, sizeof(p));
}

void OnCamAnglePost(const sg::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || call.fromOurCode || !call.object) return;
    const std::wstring key = ue_wrap::security_camera::KeyOf(call.object);
    if (key.empty()) return;
    const float rx = ReadFloat(call.object, L"rot_x", 0.f);
    const float ry = ReadFloat(call.object, L"rot_y", 0.f);
    const float zm = ReadFloat(call.object, L"zoom", 90.f);
    if (s->role() == coop::net::Role::Host) {
        CameraSyncStatePayload st{};
        st.op = co::kAim;
        WireKeyFromString(key, st.key);
        st.yaw = rx; st.pitch = ry; st.zoom = zm;
        s->SendReliable(ReliableKind::CameraSyncState, &st, sizeof(st));
    } else {
        CameraSyncIntentPayload p{};
        p.op = co::kAim;
        WireKeyFromString(key, p.key);
        p.yaw = rx; p.pitch = ry; p.zoom = zm;
        s->SendReliableToSlot(0, ReliableKind::CameraSyncIntent, &p, sizeof(p));
    }
}

void OnLapSetCamPost(const sg::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || call.fromOurCode || !call.object) return;
    void* cam = ue_wrap::security_camera::LaptopCamOf(call.object);
    const std::wstring nextKey = cam ? ue_wrap::security_camera::KeyOf(cam) : std::wstring{};
    if (nextKey == g_localWatchedKey) return;
    const std::wstring oldKey = g_localWatchedKey;
    g_localWatchedKey = nextKey;

    auto sendWatch = [&](const std::wstring& k, bool on) {
        if (k.empty()) return;
        if (s->role() == coop::net::Role::Host) {
            uint8_t& mask = g_viewers[k];
            const uint8_t before = mask;
            if (on) mask = static_cast<uint8_t>(mask | 1u);
            else    mask = static_cast<uint8_t>(mask & ~1u);
            if ((before != 0) != (mask != 0)) {
                ApplyWatchSpec(coop::prop_key_index::Find(k), mask != 0);
                BroadcastWatch(*s, k, mask);
            }
        } else {
            CameraSyncIntentPayload p{};
            p.op = co::kWatch;
            p.flag = on ? 1u : 0u;
            WireKeyFromString(k, p.key);
            s->SendReliableToSlot(0, ReliableKind::CameraSyncIntent, &p, sizeof(p));
        }
    };
    sendWatch(oldKey, false);
    sendWatch(nextKey, true);
}

void OnTvSetSecPost(const sg::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || call.fromOurCode || !call.object) return;
    const std::wstring tvKey = ue_wrap::prop::GetKeyString(call.object);
    if (tvKey.empty() || tvKey == L"None") return;
    const uint8_t isSec = ReadBool(call.object, L"isSecurity") ? 1u : 0u;
    if (s->role() == coop::net::Role::Host) {
        CameraSyncStatePayload st{};
        st.op = co::kTvBind;
        st.flag = isSec;
        WireKeyFromString(tvKey, st.tvKey);
        s->SendReliable(ReliableKind::CameraSyncState, &st, sizeof(st));
    } else {
        CameraSyncIntentPayload p{};
        p.op = co::kTvBind;
        p.flag = isSec;
        WireKeyFromString(tvKey, p.tvKey);
        s->SendReliableToSlot(0, ReliableKind::CameraSyncIntent, &p, sizeof(p));
    }
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (!g_watched) {
        g_watched = true;
        sg::WatchName(kRowCamSetAngle, 0x434D3031, nullptr, &OnCamAnglePost);
        sg::WatchName(kRowCamAddAngle, 0x434D3032, nullptr, &OnCamAnglePost);
        sg::WatchName(kRowCamSetRot,   0x434D3033, nullptr, &OnCamNoOpPost);
        sg::WatchName(kRowLapSetCam,   0x434D3034, nullptr, &OnLapSetCamPost);
        sg::WatchName(kRowLapGenCams,  0x434D3035, nullptr, &OnCamNoOpPost);
        sg::WatchName(kRowLapUpdCam,   0x434D3036, nullptr, &OnCamNoOpPost);
        sg::WatchName(kRowSliderX,     0x434D3037, nullptr, &OnCamNoOpPost);
        sg::WatchName(kRowSliderY,     0x434D3038, nullptr, &OnCamNoOpPost);
        sg::WatchName(kRowSliderZ,     0x434D3039, nullptr, &OnCamNoOpPost);
        sg::WatchName(kRowCamRename,   0x434D3041, nullptr, &OnCamNoOpPost);
        sg::WatchName(kRowTvBindCam,   0x434D3042, nullptr, &OnCamNoOpPost);
        sg::WatchName(kRowTvSetSec,    0x434D3043, nullptr, &OnTvSetSecPost);
        UE_LOGI("camera_sync: B09.8 watches registered (RAW-148/622)");
    }
}

void OnIntent(coop::net::Session& session, const CameraSyncIntentPayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || session.role() != coop::net::Role::Host || senderSlot >= coop::net::kMaxPeers) return;
    const std::wstring key = StringFromWireKey(p.key);
    if (p.op == co::kWatch) {
        if (key.empty()) return;
        uint8_t& mask = g_viewers[key];
        const uint8_t before = mask;
        if (p.flag) mask = static_cast<uint8_t>(mask | (1u << senderSlot));
        else        mask = static_cast<uint8_t>(mask & ~(1u << senderSlot));
        if ((before != 0) != (mask != 0)) {
            ApplyWatchSpec(coop::prop_key_index::Find(key), mask != 0);
            BroadcastWatch(session, key, mask);
        }
    } else if (p.op == co::kRename) {
        if (key.empty()) return;
        char buf[sizeof(p.name) + 1]{};
        std::memcpy(buf, p.name, sizeof(p.name));
        g_names[key] = buf;
        CameraSyncStatePayload st{};
        st.op = co::kRename;
        st.key = p.key;
        std::memcpy(st.name, buf, sizeof(st.name));
        session.SendReliable(ReliableKind::CameraSyncState, &st, sizeof(st));
    } else if (p.op == co::kAim) {
        if (key.empty() || !std::isfinite(p.yaw) || !std::isfinite(p.pitch) || !std::isfinite(p.zoom)) return;
        ApplyAim(coop::prop_key_index::Find(key), p.yaw, p.pitch, p.zoom);
        CameraSyncStatePayload st{};
        st.op = p.op;
        st.flag = p.flag;
        st.key = p.key;
        st.tvKey = p.tvKey;
        st.yaw = p.yaw; st.pitch = p.pitch; st.zoom = p.zoom;
        session.SendReliable(ReliableKind::CameraSyncState, &st, sizeof(st));
    } else if (p.op == co::kTvBind) {
        const std::wstring tvKey = StringFromWireKey(p.tvKey);
        if (tvKey.empty()) return;
        ApplyTvSecurity(coop::prop_key_index::Find(tvKey), p.flag != 0);
        CameraSyncStatePayload st{};
        st.op = p.op;
        st.flag = p.flag;
        st.key = p.key;
        st.tvKey = p.tvKey;
        session.SendReliable(ReliableKind::CameraSyncState, &st, sizeof(st));
    }
}

void OnState(const CameraSyncStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || senderSlot != 0) return;
    const std::wstring key = StringFromWireKey(p.key);
    if (p.op == co::kRename && !key.empty()) {
        char buf[sizeof(p.name) + 1]{};
        std::memcpy(buf, p.name, sizeof(p.name));
        g_names[key] = buf;
    } else if (p.op == co::kWatch && !key.empty()) {
        ApplyWatchSpec(coop::prop_key_index::Find(key), p.flag != 0);
    } else if (p.op == co::kAim && !key.empty()) {
        if (std::isfinite(p.yaw) && std::isfinite(p.pitch) && std::isfinite(p.zoom))
            ApplyAim(coop::prop_key_index::Find(key), p.yaw, p.pitch, p.zoom);
    } else if (p.op == co::kTvBind) {
        const std::wstring tvKey = StringFromWireKey(p.tvKey);
        if (!tvKey.empty()) ApplyTvSecurity(coop::prop_key_index::Find(tvKey), p.flag != 0);
    }
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    for (const auto& [k, nm] : g_names) {
        CameraSyncStatePayload st{};
        st.op = co::kRename;
        WireKeyFromString(k, st.key);
        std::memcpy(st.name, nm.c_str(), nm.size() < sizeof(st.name) ? nm.size() : sizeof(st.name) - 1);
        s->SendReliableToSlot(peerSlot, ReliableKind::CameraSyncState, &st, sizeof(st));
    }
    for (const auto& [k, mask] : g_viewers) {
        if (!mask) continue;
        CameraSyncStatePayload st{};
        st.op = co::kWatch;
        st.flag = 1;
        WireKeyFromString(k, st.key);
        s->SendReliableToSlot(peerSlot, ReliableKind::CameraSyncState, &st, sizeof(st));
    }
}

void OnPeerLeft(uint8_t slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host || slot >= coop::net::kMaxPeers) return;
    for (auto& [k, mask] : g_viewers) {
        const uint8_t before = mask;
        mask = static_cast<uint8_t>(mask & ~(1u << slot));
        if (before != 0 && mask == 0) {
            ApplyWatchSpec(coop::prop_key_index::Find(k), false);
            BroadcastWatch(*s, k, 0);
        }
    }
}

void OnDisconnect() {
    g_viewers.clear();
    g_names.clear();
    g_localWatchedKey.clear();
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::camera_sync
