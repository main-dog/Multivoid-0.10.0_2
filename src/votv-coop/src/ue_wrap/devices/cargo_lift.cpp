// ue_wrap/devices/cargo_lift.cpp -- reflection wrapper for cargoLift_C (RAW-432, RAW-190, RAW-555, RAW-607).

#include "ue_wrap/devices/cargo_lift.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/engine/engine_component.h"

#include <cmath>
#include <cstring>

namespace ue_wrap::cargo_lift {
namespace {

namespace E = ue_wrap::engine;
namespace R = ue_wrap::reflection;

bool ReadBoolField(void* obj, const wchar_t* name, bool& out) {
    if (!obj) return false;
    void* cls = R::ClassOf(obj);
    int32_t off = -1;
    uint8_t mask = 0;
    if (!cls || !R::FindBoolProperty(cls, name, off, mask)) return false;
    out = (*(static_cast<const uint8_t*>(obj) + off) & mask) != 0;
    return true;
}

void* ReadObjField(void* obj, const wchar_t* name) {
    if (!obj) return nullptr;
    void* cls = R::ClassOf(obj);
    const int32_t off = cls ? R::FindPropertyOffset(cls, name) : -1;
    if (off < 0) return nullptr;
    void* p = nullptr;
    std::memcpy(&p, static_cast<const uint8_t*>(obj) + off, sizeof(p));
    return (p && R::IsLive(p)) ? p : nullptr;
}

void* PlatformComponent(void* lift) {
    if (!lift || !R::IsLive(lift)) return nullptr;
    static constexpr const wchar_t* kNames[] = {
        L"lift", L"Lift", L"platform", L"Platform", L"liftPlatform", L"StaticMesh", L"mesh"
    };
    for (const wchar_t* n : kNames) {
        if (void* c = ReadObjField(lift, n)) return c;
    }
    return E::RootComponentOf(lift);
}

bool SetCompWorldLoc(void* comp, const FVector& loc) {
    if (!comp || !R::IsLive(comp)) return false;
    void* cls = R::ClassOf(comp);
    void* fn = cls ? R::FindDispatchFunctionCached(cls, L"K2_SetWorldLocation") : nullptr;
    if (!fn) return false;
    struct Params {
        FVector NewLocation;
        uint8_t bSweep;
        uint8_t _pad[3];
        uint8_t HitResult[144];
        uint8_t bTeleport;
        uint8_t _pad2[7];
    };
    ue_wrap::ParamFrame frame(fn);
    if (!frame.valid()) return false;
    frame.Set(L"NewLocation", loc);
    frame.Set<bool>(L"bSweep", false);
    frame.Set<bool>(L"bTeleport", true);
    return ue_wrap::Call(comp, frame);
}

}  // namespace

bool IsCargoLift(void* obj) {
    if (!obj || !R::IsLive(obj)) return false;
    void* liftCls = ue_wrap::object_index::ClassByName(L"cargoLift_C");
    void* objCls = R::ClassOf(obj);
    return liftCls && objCls && R::IsDescendantOfAny(objCls, &liftCls, 1);
}

std::vector<void*> FindLifts() {
    std::vector<void*> out;
    void* cls = ue_wrap::object_index::ClassByName(L"cargoLift_C");
    if (!cls) return out;
    ue_wrap::object_index::ForEachInstance(cls, [](void* ctx, void* obj, int32_t) {
        if (!obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
        static_cast<std::vector<void*>*>(ctx)->push_back(obj);
    }, &out);
    return out;
}

std::wstring KeyOf(void* lift) {
    if (!lift || !R::IsLive(lift)) return {};
    std::wstring key = ue_wrap::prop::GetActorSaveKeyString(lift);
    if (!key.empty() && key != L"None") return key;
    if (void* cls = R::ClassOf(lift)) {
        const int32_t off = R::FindPropertyOffset(cls, L"key");
        if (off >= 0) {
            R::FName fn{};
            std::memcpy(&fn, static_cast<const uint8_t*>(lift) + off, sizeof(fn));
            const std::wstring s = R::ToString(fn);
            if (!s.empty() && s != L"None") return s;
        }
    }
    return R::ToString(R::NameOf(lift));
}

bool ReadState(void* lift, LiftState& out) {
    if (!lift || !R::IsLive(lift)) return false;
    out = LiftState{};
    void* comp = PlatformComponent(lift);
    if (comp) {
        if (!E::TryGetComponentLocation(comp, out.platLoc)) return false;
    } else {
        if (!E::TryGetActorLocation(lift, out.platLoc)) return false;
    }
    bool moving = false;
    if (ReadBoolField(lift, L"moving", moving) || ReadBoolField(lift, L"isMoving", moving)) {
        out.moving = moving;
    }
    bool dirBool = false;
    if (ReadBoolField(lift, L"dir", dirBool) || ReadBoolField(lift, L"up", dirBool) ||
        ReadBoolField(lift, L"dirUp", dirBool) || ReadBoolField(lift, L"goingUp", dirBool)) {
        out.direction = dirBool ? 1u : 0u;
    } else if (void* cls = R::ClassOf(lift)) {
        const int32_t off = R::FindPropertyOffset(cls, L"dir");
        if (off >= 0) {
            const uint8_t b = *(static_cast<const uint8_t*>(lift) + off);
            out.direction = b != 0 ? 1u : 0u;
        } else {
            bool down = false;
            if (ReadBoolField(lift, L"down", down)) out.direction = down ? 0u : 1u;
        }
    }
    return true;
}

bool PlatformBounds(void* lift, FVector& outOrigin, FVector& outExtent) {
    if (!lift || !R::IsLive(lift)) return false;
    if (E::GetActorBounds(lift, true, outOrigin, outExtent)) return true;
    void* comp = PlatformComponent(lift);
    if (!comp || !E::TryGetComponentLocation(comp, outOrigin)) return false;
    outExtent = FVector{140.f, 140.f, 20.f};
    return true;
}

bool SetPlatformLocation(void* lift, const FVector& worldLoc) {
    void* comp = PlatformComponent(lift);
    if (comp && comp != E::RootComponentOf(lift)) {
        if (SetCompWorldLoc(comp, worldLoc)) return true;
    }
    return E::SetActorLocation(lift, worldLoc);
}

bool CallAction(void* lift, void* player, uint8_t action) {
    if (!lift || !R::IsLive(lift)) return false;
    void* cls = R::ClassOf(lift);
    if (!cls) return false;
    if (void* fn = R::FindDispatchFunctionCached(cls, L"actionOptionIndex")) {
        ue_wrap::ParamFrame frame(fn);
        if (frame.valid()) {
            frame.Set<void*>(L"player", player);
            frame.Set<uint8_t>(L"action", action);
            if (ue_wrap::Call(lift, frame)) return true;
        }
    }
    if (void* fn = R::FindDispatchFunctionCached(cls, L"player_use")) {
        ue_wrap::ParamFrame frame(fn);
        if (frame.valid()) {
            frame.Set<void*>(L"player", player);
            return ue_wrap::Call(lift, frame);
        }
    }
    return false;
}

bool SetActorTickForMirror(void* lift, bool enabled) {
    if (!lift || !R::IsLive(lift)) return false;
    return E::SetActorTickEnabled(lift, enabled);
}

}  // namespace ue_wrap::cargo_lift
