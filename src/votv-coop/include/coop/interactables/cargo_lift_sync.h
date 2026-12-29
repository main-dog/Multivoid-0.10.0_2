// coop/interactables/cargo_lift_sync.h -- cargo lift platform sync, cargo claiming & puppet riding
// (RAW-432, RAW-190, RAW-555, RAW-607). Game thread throughout.

#pragma once

#include "coop/net/protocol.h"

#include <cstdint>

namespace coop::net { class Session; }

namespace coop::cargo_lift_sync {

void Install(coop::net::Session* session);
void Tick();
void OnIntent(const coop::net::CargoLiftIntentPayload& p, uint8_t senderSlot);
void OnState(const coop::net::CargoLiftStatePayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnDisconnect();

}  // namespace coop::cargo_lift_sync
