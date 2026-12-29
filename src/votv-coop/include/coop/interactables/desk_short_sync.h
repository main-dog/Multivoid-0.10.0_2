// coop/interactables/desk_short_sync.h -- base desk shortCircuit sync (RAW-519).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct DeskShortStatePayload;
}  // namespace coop::net

namespace coop::desk_short_sync {

void Install(coop::net::Session* session);
void OnPacket(coop::net::Session& session, const coop::net::DeskShortStatePayload& p, uint8_t senderSlot);
void OnDisconnect();

}  // namespace coop::desk_short_sync
