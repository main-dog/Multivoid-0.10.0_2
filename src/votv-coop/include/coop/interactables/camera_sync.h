// coop/interactables/camera_sync.h -- security camera watch/aim/rename/TV bind (RAW-148 [S1] / RAW-622).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct CameraSyncIntentPayload;
struct CameraSyncStatePayload;
}  // namespace coop::net

namespace coop::camera_sync {

void Install(coop::net::Session* session);
void OnIntent(coop::net::Session& session, const coop::net::CameraSyncIntentPayload& p, uint8_t senderSlot);
void OnState(const coop::net::CameraSyncStatePayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnPeerLeft(uint8_t slot);
void OnDisconnect();

}  // namespace coop::camera_sync
