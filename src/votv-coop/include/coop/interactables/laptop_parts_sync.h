// coop/interactables/laptop_parts_sync.h -- base PC 5 cabled child parts sync (RAW-153).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct LaptopPartsStatePayload;
struct LaptopPartsIntentPayload;
}  // namespace coop::net

namespace coop::laptop_parts_sync {

void Install(coop::net::Session* session);
void Tick(coop::net::Session& session);
void OnState(const coop::net::LaptopPartsStatePayload& p, uint8_t senderSlot);
void OnIntent(coop::net::Session& session, const coop::net::LaptopPartsIntentPayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnDisconnect();

}  // namespace coop::laptop_parts_sync
