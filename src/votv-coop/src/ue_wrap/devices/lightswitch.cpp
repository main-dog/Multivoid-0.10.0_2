// ue_wrap/devices/lightswitch.cpp -- see ue_wrap/devices/lightswitch.h. Engine access for VOTV
// light groups (Atrigger_lightRoot_C). Offsets are resolved from the live class by member name; a member
// the name does not find leaves its lane off, said once, and no offset is guessed.

#include "ue_wrap/devices/lightswitch.h"

#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/field_io.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"

#include <atomic>
#include <cstdint>

namespace ue_wrap::lightswitch {
namespace {

namespace R = reflection;

std::atomic<bool> g_resolved{false};

// Q-08: CachedObjRef so world reloads never hold stale UClass* / UFunction* pointers.
CachedObjRef g_rootClsRef;
int32_t g_keyOff      = -1;
int32_t g_isActiveOff = -1;
int32_t g_breakerOff  = -1;

CachedObjRef g_swClsRef;
int32_t g_swKeyOff    = -1;
int32_t g_swAOff      = -1;
int32_t g_objectsOff  = -1;

void* RootClass() {
    void* cls = g_rootClsRef.Get();
    if (!cls) {
        cls = object_index::ClassByName(L"trigger_lightRoot_C");
        if (!cls) cls = R::FindClass(L"trigger_lightRoot_C");
        if (cls) g_rootClsRef.Set(cls);
    }
    return cls;
}

void* SwitchClass() {
    void* cls = g_swClsRef.Get();
    if (!cls) {
        cls = object_index::ClassByName(L"lightswitch_C");
        if (!cls) cls = R::FindClass(L"lightswitch_C");
        if (cls) g_swClsRef.Set(cls);
    }
    return cls;
}

}  // namespace

bool EnsureResolved() {
    void* rootCls = RootClass();
    if (!rootCls) return false;
    if (g_keyOff >= 0 && g_isActiveOff >= 0) return true;
    const int32_t keyOff = R::FindPropertyOffset(rootCls, L"Key");
    const int32_t isActiveOff = R::FindPropertyOffset(rootCls, L"IsActive");
    g_breakerOff = R::FindPropertyOffset(rootCls, L"Active");
    if (keyOff < 0 || isActiveOff < 0) return false;
    g_keyOff = keyOff;
    g_isActiveOff = isActiveOff;
    g_resolved.store(true, std::memory_order_release);
    UE_LOGI("lightswitch: resolved trigger_lightRoot_C=%p Key@0x%04X IsActive@0x%04X (CachedObjRef Q-08)",
            rootCls, keyOff, isActiveOff);
    return true;
}


bool IsLightRoot(void* obj) {
    if (!obj || !R::IsLive(obj)) return false;
    void* rootCls = RootClass();
    if (!rootCls) return false;
    void* cls = R::ClassOf(obj);
    if (!cls) return false;
    void* bases[1] = { rootCls };
    return R::IsDescendantOfAny(cls, bases, 1);
}

std::wstring GetKeyString(void* root) {
    if (!root || g_keyOff < 0) return std::wstring();
    const R::FName& key = *reinterpret_cast<const R::FName*>(
        reinterpret_cast<const char*>(root) + g_keyOff);
    return R::ToString(key);
}

bool TryReadActive(void* root, bool& on) {
    if (!root || g_isActiveOff < 0) return false;
    on = *reinterpret_cast<const bool*>(
        reinterpret_cast<const char*>(root) + g_isActiveOff);
    return true;
}

// --- The light SWITCH (Alightswitch_C) ---

bool EnsureSwitchResolved() {
    void* cls = SwitchClass();
    if (!cls) return false;
    if (g_swKeyOff >= 0 && g_swAOff >= 0) return true;
    const int32_t keyOff = R::FindPropertyOffset(cls, L"Key");
    const int32_t aOff = R::FindPropertyOffset(cls, L"A");
    g_objectsOff = R::FindPropertyOffset(cls, L"objects");
    if (keyOff < 0 || aOff < 0) return false;
    g_swKeyOff = keyOff;
    g_swAOff = aOff;
    UE_LOGI("lightswitch: resolved switch lightswitch_C=%p Key@0x%04X A@0x%04X objects@0x%04X (CachedObjRef Q-08)",
            cls, keyOff, aOff, g_objectsOff);
    return true;
}

bool IsLightSwitch(void* obj) {
    if (!obj || !R::IsLive(obj)) return false;
    void* swCls = SwitchClass();
    if (!swCls) return false;
    void* cls = R::ClassOf(obj);
    if (!cls) return false;
    void* bases[1] = { swCls };
    return R::IsDescendantOfAny(cls, bases, 1);
}

std::wstring GetSwitchKeyString(void* sw) {
    if (!sw || g_swKeyOff < 0) return std::wstring();
    const R::FName& key = *reinterpret_cast<const R::FName*>(
        reinterpret_cast<const char*>(sw) + g_swKeyOff);
    return R::ToString(key);
}

bool TryReadSwitchA(void* sw, bool& on) {
    if (!sw || g_swAOff < 0) return false;
    on = *reinterpret_cast<const bool*>(reinterpret_cast<const char*>(sw) + g_swAOff);
    return true;
}

bool CallUse(void* sw) {
    if (!sw || !R::IsLive(sw)) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(sw), L"use");
    if (!fn) return false;
    ParamFrame f(fn);
    if (!f.valid()) return false;
    return Call(sw, f);
}

// --- The GROUP as a synced entity -----------------------------------------

void* SwitchRoot(void* sw) {
    if (!sw || g_objectsOff < 0 || !EnsureResolved()) return nullptr;
    const auto* arr = reinterpret_cast<const field_io::TArrayView*>(reinterpret_cast<const char*>(sw) + g_objectsOff);
    if (!arr->data || arr->num <= 0) return nullptr;
    void* first = *reinterpret_cast<void* const*>(arr->data);
    return (first && R::IsLive(first) && IsLightRoot(first)) ? first : nullptr;
}

bool CallRunTrigger(void* root, int32_t index) {
    if (!root || !R::IsLive(root)) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(root), L"runTrigger");
    if (!fn) return false;
    ParamFrame f(fn);
    if (!f.valid()) return false;
    f.Set<void*>(L"owner", root);
    f.Set<int32_t>(L"index", index);
    return Call(root, f);
}

bool ApplyGroupState(void* root, bool on) { return CallRunTrigger(root, on ? 1 : 2); }

bool TryReadBreaker(void* root, bool& open) {
    if (!root || g_breakerOff < 0) return false;
    open = *reinterpret_cast<const bool*>(reinterpret_cast<const char*>(root) + g_breakerOff);
    return true;
}

bool CallSetBreaker(void* root, bool open) {
    if (!root || !R::IsLive(root)) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(root), L"SetActive");
    if (!fn) return false;
    ParamFrame f(fn);
    if (!f.valid()) return false;
    f.Set<bool>(L"active", open);
    return Call(root, f);
}

}  // namespace ue_wrap::lightswitch
