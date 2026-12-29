// coop/props/child_break_sync.h -- prop_bunkhouseDoor_C & customPlank_C::cut sync (RAW-474/236/486/756).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct ChildBreakIntentPayload;
struct ChildBreakStatePayload;
}  // namespace coop::net

namespace coop::child_break_sync {

void Install(coop::net::Session* session);
void OnIntent(coop::net::Session& session, const coop::net::ChildBreakIntentPayload& p, uint8_t senderSlot);
void OnState(const coop::net::ChildBreakStatePayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int peerSlot);
void OnDisconnect();

}  // namespace coop::child_break_sync
