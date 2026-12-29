// coop/world/poster_sync.h -- host-authoritative poster_c wall map / poster sync (RAW-623).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct PosterSyncStatePayload;
}  // namespace coop::net

namespace coop::poster_sync {

void Install(coop::net::Session* session);
void Tick(coop::net::Session& session);
void OnPacket(const coop::net::PosterSyncStatePayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnWorldChange();
void OnDisconnect();

}  // namespace coop::poster_sync
