// coop/interactables/gasoline_sync.h -- cremator valve, prop_gascan_C fuel & woodchipper feed/chippingSnd (B09.9).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct GasolineIntentPayload;
struct GasolineStatePayload;
struct WoodchipperFeedIntentPayload;
}  // namespace coop::net

namespace coop::gasoline_sync {

void Install(coop::net::Session* session);
void OnIntent(coop::net::Session& session, const coop::net::GasolineIntentPayload& p, uint8_t senderSlot);
void OnState(const coop::net::GasolineStatePayload& p, uint8_t senderSlot);
void OnWoodchipperFeed(coop::net::Session& session, const coop::net::WoodchipperFeedIntentPayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnDisconnect();

}  // namespace coop::gasoline_sync
