// coop/voice/voice_spatial.h -- pure spatial attenuation and panning helper for proximity voice.
//
// Extracted so unit tests can exercise the exact mixer math (including the no-body rule for
// RAW-070: a peer with no live body in this world is silent when voice is range-limited or
// whispered, never played at 100% map-wide volume).

#pragma once

#include <cmath>

namespace coop::voice {

// Vertical fade scales with the voice range: 3200 cm fade at the 4800 cm default.
inline constexpr float kVerticalFadeRatio = 3200.0f / 4800.0f;
inline constexpr float kSpatialPi = 3.14159265358979f;

inline void ComputeSpatialGains(bool posValid, float rangeCm, float defaultRangeCm,
                                bool whispering, float dx, float dy, float dz,
                                float listenerYawRad, float& outGainL, float& outGainR) {
    if (!posValid) {
        // RAW-070: when voice is proximity-limited or whispered and we have no valid speaker body
        // in the listener's world (e.g. still loading or on another map), silence the speaker
        // rather than blasting at full volume everywhere.
        if (rangeCm > 0.0f || whispering) {
            outGainL = 0.0f;
            outGainR = 0.0f;
        } else {
            outGainL = 1.0f;
            outGainR = 1.0f;
        }
        return;
    }

    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    float att = 1.0f;    // SVC AL_LINEAR_DISTANCE: 1 - dist / maxDist
    float vfade = 1.0f;  // SVC vertical fade: 1 - |dz| / fade
    if (rangeCm > 0.0f || whispering) {
        const float base = rangeCm > 0.0f ? rangeCm : defaultRangeCm;
        const float maxDist = whispering ? base * 0.5f : base;
        att = (maxDist > 0.0f) ? (1.0f - dist / maxDist) : 0.0f;
        if (att < 0.0f) att = 0.0f;
        if (att > 1.0f) att = 1.0f;
        const float fadeSpan = base * kVerticalFadeRatio;
        vfade = (fadeSpan > 0.0f) ? (1.0f - std::fabs(dz) / fadeSpan) : 0.0f;
        if (vfade < 0.0f) vfade = 0.0f;
    }

    // SVC REDUCED-mode pan: lateral/forward in listener space (UE: yaw 0 = +X, right = (-sin, cos)).
    const float fwd = dx * std::cos(listenerYawRad) + dy * std::sin(listenerYawRad);
    const float lat = -dx * std::sin(listenerYawRad) + dy * std::cos(listenerYawRad);
    float pan = 0.0f;
    if (dist > 1.0f) {
        pan = std::atan2(lat, fwd) / kSpatialPi;  // [-1, 1]
        if (pan > 0.5f) pan = 0.5f;
        if (pan < -0.5f) pan = -0.5f;
    }
    float volL = 1.0f - pan * 1.4f;
    float volR = 1.0f + pan * 1.4f;
    if (volL > 1.0f) volL = 1.0f;
    if (volL < 0.3f) volL = 0.3f;
    if (volR > 1.0f) volR = 1.0f;
    if (volR < 0.3f) volR = 0.3f;

    const float g = att * vfade;
    outGainL = g * volL;
    outGainR = g * volR;
}

}  // namespace coop::voice
