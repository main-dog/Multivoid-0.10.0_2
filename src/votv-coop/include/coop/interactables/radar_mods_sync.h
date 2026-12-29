// coop/interactables/radar_mods_sync.h -- host-authoritative panel_radar_C 4 module slots (RAW-183).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct RadarModsStatePayload;
}  // namespace coop::net

namespace coop::radar_mods_sync {

void Install(coop::net::Session* session);
void Tick(coop::net::Session& session);
void OnPacket(coop::net::Session& session, const coop::net::RadarModsStatePayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnWorldChange();
void OnDisconnect();

}  // namespace coop::radar_mods_sync
