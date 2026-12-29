// coop/player/chair_seat.h -- chair/swing sitting replication and dynamic seat claim (RAW-076, RAW-161).
// Game thread throughout.

#pragma once

#include "coop/net/protocol.h"

#include <cstdint>

namespace coop::net { class Session; }

namespace coop::chair_seat {

void Install(coop::net::Session* session);
void Tick();
void TickPuppets();
void OnReliable(const coop::net::ChairSeatStatePayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnDisconnectForSlot(int slot);
void OnDisconnect();

// True when the local player is seated on a non-ATV chair/swing.
bool IsLocalSeated();

}  // namespace coop::chair_seat
