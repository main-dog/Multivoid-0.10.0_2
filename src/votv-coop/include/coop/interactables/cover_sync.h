// coop/interactables/cover_sync.h -- host-authoritative desk back panels & generator maintenance doors (RAW-041/345/433).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct CoverIntentPayload;
struct CoverStatePayload;
}  // namespace coop::net

namespace coop::cover_sync {

void Install(coop::net::Session* session);
void Tick(coop::net::Session& session);
void OnIntent(coop::net::Session& session, const coop::net::CoverIntentPayload& p, uint8_t senderSlot);
void OnState(const coop::net::CoverStatePayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnDisconnect();

}  // namespace coop::cover_sync
