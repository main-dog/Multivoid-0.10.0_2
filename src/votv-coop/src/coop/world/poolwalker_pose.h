#pragma once

#include "coop/element/element.h"
#include "coop/net/protocol.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/world_identity.h"
#include <chrono>
#include <string>

namespace coop::poolwalker_pose {
// One level-placed character. A pose outside the element range identifies
// the shared placement, never a request to spawn, adopt or destroy an NPC.
// Peers lacking that sublevel have nothing to update.
constexpr uint32_t kPlacement = 0x504f4f4c;
static_assert(kPlacement >= element::kMaxElements);

inline void* LocalPlacement() {
    namespace OI = ue_wrap::object_index;
    namespace WI = ue_wrap::world_identity;
    namespace R = ue_wrap::reflection;
    static ue_wrap::CachedObjRef actor;
    static std::chrono::steady_clock::time_point next{};
    if (auto* p = actor.Get(); p && WI::CurrentWorld() && WI::WorldOf(p) == WI::CurrentWorld()) return p;
    auto now = std::chrono::steady_clock::now();
    if (now < next) return nullptr;
    next = now + std::chrono::milliseconds(500);
    void* cls = OI::ClassByName(L"poolwalker_C");
    if (!cls || !WI::CurrentWorld()) return nullptr;
    struct Found {void* only = nullptr; unsigned n = 0;} found;
    OI::ForEachInstance(cls, [](void* context, void* p, int32_t) {
        if (!p || !R::IsLive(p) || WI::WorldOf(p) != WI::CurrentWorld()) return;
        auto* level = R::OuterOf(p);
        auto* package = level ? R::OuterOf(level) : nullptr;
        if (!package) return;
        auto name = R::ToString(R::NameOf(package));
        for (auto& ch : name) if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
        auto pos = name.find_last_of(L'/');
        if (pos != std::wstring::npos) name.erase(0, pos + 1);
        if (name != L"untitled_137" && name.find(L"untitled_137_levelinstance_") != 0) return;
        auto& f = *static_cast<Found*>(context);
        f.only = p;
        ++f.n;
    }, &found);
    if (found.n != 1) return nullptr;
    actor.Set(found.only);
    return found.only;
}

inline bool Read(net::WorldActorPoseSnapshot& out) {
    namespace E = ue_wrap::engine;
    void* actor = LocalPlacement();
    ue_wrap::FVector p{};
    ue_wrap::FRotator r{};
    if (!actor || !E::TryGetActorLocation(actor,p) || !E::TryGetActorRotation(actor,r)) return false;
    out.elementId = kPlacement;
    out.x = p.X;
    out.y = p.Y;
    out.z = p.Z;
    out.yaw = r.Yaw;
    out.pitch = r.Pitch;
    out.roll = r.Roll;
    return true;
}

inline uint64_t applied = 0;
inline void Apply(const net::WorldActorPoseSnapshot& in) {
    // Native movement resumes automatically between visits. Never park a
    // client-only walker permanently when the host streams out the tile.
    if (auto* a = LocalPlacement()) {
        if (ue_wrap::engine::SetActorLocation(a,{in.x,in.y,in.z})) ++applied;
        ue_wrap::engine::SetActorRotation(a,{in.pitch,in.yaw,in.roll});
    }
}
} // namespace coop::poolwalker_pose
