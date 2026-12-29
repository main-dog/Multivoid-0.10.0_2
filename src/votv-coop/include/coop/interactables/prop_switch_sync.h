// coop/interactables/prop_switch_sync.h -- store lamps, wall light, spotlight head, hot plate, heater + click cue (RAW-463/467).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct PropSwitchIntentPayload;
struct PropSwitchStatePayload;
}  // namespace coop::net

namespace coop::prop_switch_sync {

void Install(coop::net::Session* session);
void OnIntent(coop::net::Session& session, const coop::net::PropSwitchIntentPayload& p, uint8_t senderSlot);
void OnState(const coop::net::PropSwitchStatePayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnDisconnect();

}  // namespace coop::prop_switch_sync
