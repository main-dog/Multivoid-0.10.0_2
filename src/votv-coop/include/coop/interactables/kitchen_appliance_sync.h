// coop/interactables/kitchen_appliance_sync.h -- mini-oven & grill sync (RAW-187 [S1] / RAW-237).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct KitchenActionIntentPayload;
struct KitchenApplianceStatePayload;
}  // namespace coop::net

namespace coop::kitchen_appliance_sync {

void Install(coop::net::Session* session);
void Tick(coop::net::Session& session);
void OnIntent(coop::net::Session& session, const coop::net::KitchenActionIntentPayload& p, uint8_t senderSlot);
void OnState(const coop::net::KitchenApplianceStatePayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnWorldChange();
void OnDisconnect();

}  // namespace coop::kitchen_appliance_sync
