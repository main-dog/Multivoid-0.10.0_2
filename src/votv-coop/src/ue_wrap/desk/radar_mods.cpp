// ue_wrap/desk/radar_mods.cpp -- see ue_wrap/desk/radar_mods.h (RAW-183).

#include "ue_wrap/desk/radar_mods.h"

#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/component_calls.h"
#include "ue_wrap/core/field_io.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"

#include <chrono>
#include <cstring>

namespace ue_wrap::radar_mods {
namespace {

namespace R = ue_wrap::reflection;

CachedObjRef g_radar;
int32_t g_offUpgrades = -1;
bool g_resolved = false;
std::chrono::steady_clock::time_point g_nextTry{};

}  // namespace

bool EnsureResolved() {
    if (g_resolved && g_radar.Get()) return true;
    const auto now = std::chrono::steady_clock::now();
    if (now < g_nextTry) return false;
    g_nextTry = now + std::chrono::seconds(1);

    void* cls = object_index::ClassByName(L"panel_radar_C");
    if (!cls) return false;
    if (g_offUpgrades < 0) g_offUpgrades = R::FindPropertyOffset(cls, L"upgrades");
    if (g_offUpgrades < 0) return false;

    void* inst = nullptr;
    object_index::ForEachInstance(cls, [](void* ctx, void* obj, int32_t) {
        auto** out = static_cast<void**>(ctx);
        if (!*out && obj && R::IsLive(obj)) *out = obj;
    }, &inst);
    if (!inst) return false;
    g_radar.Set(inst);
    g_resolved = true;
    UE_LOGI("radar_mods: resolved panel_radar_C (upgrades=0x%X)", g_offUpgrades);
    return true;
}

void* Instance() {
    return g_radar.Get();
}

bool ReadArray(uint8_t out[kSlots]) {
    std::memset(out, 0, kSlots);
    void* r = g_radar.Get();
    if (!r || g_offUpgrades < 0) return false;
    const auto* arr = reinterpret_cast<const field_io::TArrayView*>(
        reinterpret_cast<const uint8_t*>(r) + g_offUpgrades);
    if (!arr->data || arr->num <= 0) return false;
    const auto* bytes = reinterpret_cast<const uint8_t*>(arr->data);
    const int n = arr->num < kSlots ? arr->num : kSlots;
    for (int i = 0; i < n; ++i) out[i] = bytes[i];
    return true;
}

bool WriteArray(const uint8_t in[kSlots]) {
    void* r = g_radar.Get();
    if (!r || g_offUpgrades < 0) return false;
    auto* arr = reinterpret_cast<field_io::TArrayView*>(
        reinterpret_cast<uint8_t*>(r) + g_offUpgrades);
    if (!arr->data || arr->num < kSlots) return false;
    auto* bytes = reinterpret_cast<uint8_t*>(arr->data);
    std::memcpy(bytes, in, kSlots);
    return true;
}

bool CallUpdModules() {
    void* r = g_radar.Get();
    if (!r) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(r), L"updModules");
    return fn && component_calls::CallParamless(r, fn);
}

void ResetCache() {
    g_radar.Set(nullptr);
    g_resolved = false;
    g_nextTry = {};
}

}  // namespace ue_wrap::radar_mods
