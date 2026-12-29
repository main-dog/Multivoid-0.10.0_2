// coop/items/link_sync.h -- host-authoritative B17.2 linked objects & hook take-back sync.

#pragma once

#include "coop/items/link_policy.h"
#include "coop/net/protocol.h"

#include <cstdint>

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::link_sync {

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

void OnIntent(int senderSlot, const coop::net::LinkSyncIntentPayload& p);
void OnState(const coop::net::LinkSyncStatePayload& p);
void QueueConnectBroadcastForSlot(int slot);

bool HostCommitLink(uint32_t linkId, uint8_t actorSlot, coop::link_policy::LinkOp op,
                    uint32_t eidA, uint32_t eidB, float x, float y, float z, float maxDist,
                    uint8_t flags, const char* key);

uint32_t ClientSendIntent(uint32_t linkId, coop::link_policy::LinkOp op,
                          uint32_t eidA, uint32_t eidB, float x, float y, float z, float maxDist,
                          uint8_t flags, const char* key);

Stats DebugStats();

}  // namespace coop::link_sync
