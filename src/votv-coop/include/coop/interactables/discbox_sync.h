// coop/interactables/discbox_sync.h -- host-authoritative USB stick box (prop_discBox_C, RAW-233).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct DiscBoxStatePayload;
}  // namespace coop::net

namespace coop::discbox_sync {

void Install(coop::net::Session* session);
void Tick(coop::net::Session& session);
void OnPacket(coop::net::Session& session, const coop::net::DiscBoxStatePayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnWorldChange();
void OnDisconnect();

}  // namespace coop::discbox_sync
