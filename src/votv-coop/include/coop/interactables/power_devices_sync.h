// coop/interactables/power_devices_sync.h -- B09.5 unified power devices sync (RAW-145/146/435/692).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct PowerDeviceIntentPayload;
struct PowerDeviceStatePayload;
}  // namespace coop::net

namespace coop::power_devices_sync {

void Install(coop::net::Session* session);
void Tick(coop::net::Session& session);
void OnIntent(coop::net::Session& session, const coop::net::PowerDeviceIntentPayload& p, uint8_t senderSlot);
void OnState(const coop::net::PowerDeviceStatePayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnWorldChange();
void OnDisconnect();

}  // namespace coop::power_devices_sync
