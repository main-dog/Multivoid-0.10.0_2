// ue_wrap/desk/radar_mods.h -- panel_radar_C 4-slot upgrades wrapper (RAW-183).
#pragma once

#include <cstdint>

namespace ue_wrap::radar_mods {

inline constexpr int kSlots = 4;

bool EnsureResolved();
void* Instance();
bool ReadArray(uint8_t out[kSlots]);
bool WriteArray(const uint8_t in[kSlots]);
bool CallUpdModules();
void ResetCache();

}  // namespace ue_wrap::radar_mods
