// coop/player/nightmare_roll.h -- per-player nightmare roll for peers resting at dilation 1
// (clients, and host resting alone under net.sleep_all=1). RAW-394 / RAW-601.
// Game thread throughout.

#pragma once

#include <cstdint>

namespace coop::net { class Session; }

namespace coop::nightmare_roll {

void Install(coop::net::Session* session);
void Tick();
void OnDisconnect();

// For drills: trigger a local nightmare immediately if currently resting.
bool TriggerForDrill();
uint32_t TriggeredCount();

}  // namespace coop::nightmare_roll
