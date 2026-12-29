// coop/creatures/npc_mirror_pace.h -- distance-based client NPC mirror update pacing (RAW-114).
//
// Far mirrors move in the engine every 2nd or 4th frame with per-eid phase staggering so a horde
// far from the player does not spike GameThread every single frame. First poses and teleports
// always bypass pacing immediately.

#pragma once

#include <cstdint>

namespace coop::npc_mirror {

inline constexpr float kNearDistCm = 3000.0f;  // <= 30 m: every frame
inline constexpr float kMidDistCm  = 8000.0f;  // 30..80 m: every 2nd frame; > 80 m: every 4th frame

inline uint32_t StrideForDistanceSq(float distSqCm) {
    if (distSqCm <= kNearDistCm * kNearDistCm) return 1u;
    if (distSqCm <= kMidDistCm * kMidDistCm) return 2u;
    return 4u;
}

inline bool ShouldApplyThisFrame(uint32_t frameIdx, uint32_t eid, float distSqCm,
                                 bool forceImmediate) {
    if (forceImmediate) return true;
    const uint32_t stride = StrideForDistanceSq(distSqCm);
    if (stride <= 1u) return true;
    return ((frameIdx + eid) % stride) == 0u;
}

}  // namespace coop::npc_mirror
