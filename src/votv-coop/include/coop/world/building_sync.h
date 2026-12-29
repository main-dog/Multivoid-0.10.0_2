// coop/world/building_sync.h -- host-authoritative B17.1 building, nails, posters & decor sync.

#pragma once

#include "coop/net/protocol.h"
#include "coop/world/building_policy.h"

#include <cstdint>

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::building_sync {

struct Stats {
    uint64_t intentsSent = 0;
    uint64_t intentsAccepted = 0;
    uint64_t intentsRefused = 0;
    uint64_t statesApplied = 0;
    uint64_t replaySent = 0;
    size_t ledgerSize = 0;
};

void Install(coop::net::Session* session);
void Tick();
void OnDisconnect();
void OnPeerGone(uint8_t slot);

void OnIntent(int senderSlot, const coop::net::BuildingIntentPayload& p);
void OnState(const coop::net::BuildingStatePayload& p);
void QueueConnectBroadcastForSlot(int slot);

bool HostCommitPiece(uint32_t pieceId, uint8_t actorSlot, coop::building_policy::BuildOp op,
                     float x, float y, float z, float pitch, float yaw, float roll,
                     float health, uint8_t flags, const char* className);

uint32_t ClientSendIntent(uint32_t pieceId, coop::building_policy::BuildOp op,
                          float x, float y, float z, float pitch, float yaw, float roll,
                          float matCost, uint8_t flags, const char* className);

Stats DebugStats();

}  // namespace coop::building_sync
