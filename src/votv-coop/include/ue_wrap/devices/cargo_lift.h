// ue_wrap/devices/cargo_lift.h -- reflection wrapper for cargoLift_C (RAW-432, RAW-190, RAW-555, RAW-607).
// Game thread only.

#pragma once

#include "ue_wrap/core/types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ue_wrap::cargo_lift {

struct LiftState {
    FVector platLoc{};
    bool moving = false;
    uint8_t direction = 0;  // 0=unknown/down, 1=up
};

bool IsCargoLift(void* obj);
std::vector<void*> FindLifts();
std::wstring KeyOf(void* lift);
bool ReadState(void* lift, LiftState& out);
bool PlatformBounds(void* lift, FVector& outOrigin, FVector& outExtent);
bool SetPlatformLocation(void* lift, const FVector& worldLoc);
bool CallAction(void* lift, void* player, uint8_t action);
bool SetActorTickForMirror(void* lift, bool enabled);

}  // namespace ue_wrap::cargo_lift
