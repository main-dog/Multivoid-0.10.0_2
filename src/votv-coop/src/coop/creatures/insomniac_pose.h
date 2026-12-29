#pragma once

#include "coop/net/protocol.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/engine/engine_component.h"
#include <algorithm>
#include <cmath>

namespace coop::insomniac_pose {
// The parked graph never advances the alpha of its two dynamic materials.
// Use the last byte of the existing 44-byte NPC pose only when flagged.
// Old hosts leave this bit clear. No other class consumes this byte.
constexpr uint8_t kHasAlpha = 0x20;

inline void Read(void* actor, net::EntityPoseSnapshot& pose) {
    namespace R = ue_wrap::reflection;
    int off = R::FindPropertyOffset(R::ClassOf(actor), L"alpha");
    if (off < 0) return;
    float alpha = *reinterpret_cast<float*>(static_cast<uint8_t*>(actor) + off);
    if (!std::isfinite(alpha)) return;
    pose.stateBits |= kHasAlpha;
    pose._pad = static_cast<uint8_t>(std::lround(std::clamp(alpha, 0.f, 1.f) * 255.f));
}

inline bool Apply(void* actor, uint8_t value) {
    namespace R = ue_wrap::reflection;
    if (!actor || R::ClassNameOf(actor) != L"insomniac_C") return false;
    for (auto field : {L"dynmat_body", L"dynmat_eyes"}) {
        int off = R::FindPropertyOffset(R::ClassOf(actor), field);
        if (off < 0) return false;
        auto* mat = *reinterpret_cast<void**>(static_cast<uint8_t*>(actor) + off);
        if (!mat || !R::IsLive(mat) ||
            !ue_wrap::engine::SetScalarParameterValue(mat, L"alpha", value / 255.f)) return false;
    }
    return true;
}
} // namespace coop::insomniac_pose
