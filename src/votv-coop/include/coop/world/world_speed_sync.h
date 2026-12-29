// coop/world/world_speed_sync.h -- host-authored non-sleep global world time dilation (time clock, RAW-137).
// Game thread throughout.

#pragma once

#include "coop/net/protocol.h"

namespace coop::net { class Session; }

namespace coop::world_speed_sync {

void Install(coop::net::Session* session);
void Tick();
void OnReliable(const coop::net::WorldSpeedPayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnDisconnect();

// Target non-sleep world time dilation (1.0f on host/disconnected, host's last clock dilation on client).
float TargetWorldDilation();

}  // namespace coop::world_speed_sync
