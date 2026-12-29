// coop/gamefix/panel_color_policy.h -- pure testable panel-color repair rule (RAW-012 / Phase 4.1).
//
// Only exact (0, 0, 0, 0) entries are treated as corrupted. A legitimate user dark-panel choice
// has A = 1.0f (e.g. (0, 0, 0, 1)) and is never touched.

#pragma once

#include "ue_wrap/core/types.h"

#include <cstdint>

namespace coop::gamefix::panel_color_fix {

inline bool IsZeroPanelColor(const ue_wrap::FLinearColor& c) {
    return c.R == 0.f && c.G == 0.f && c.B == 0.f && c.A == 0.f;
}

// Repairs each corrupted (0,0,0,0) channel individually from CDO (if non-zero) or built-in fallback.
// Returns a 5-bit mask of channels that were repaired (0 = none corrupted).
inline uint8_t RepairPanelColors(ue_wrap::FLinearColor cur[5],
                                 const ue_wrap::FLinearColor cdo[5],
                                 bool haveCdo,
                                 const ue_wrap::FLinearColor fallback[5]) {
    uint8_t repairedMask = 0;
    for (int i = 0; i < 5; ++i) {
        if (!IsZeroPanelColor(cur[i])) continue;
        if (haveCdo && !IsZeroPanelColor(cdo[i])) cur[i] = cdo[i];
        else cur[i] = fallback[i];
        repairedMask |= static_cast<uint8_t>(1u << i);
    }
    return repairedMask;
}

}  // namespace coop::gamefix::panel_color_fix
