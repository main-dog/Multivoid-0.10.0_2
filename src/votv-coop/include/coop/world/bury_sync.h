// coop/world/bury_sync.h -- host-authoritative B17.4 buried loot, metal detector & vein mining sync.

#pragma once

#include "coop/net/protocol.h"
#include "coop/world/bury_policy.h"

#include <cstdint>

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::bury_sync {

inline constexpr uint8_t kDomainId = 1;

struct Stats {
    uint64_t intentsSent = 0;
    uint64_t intentsAccepted = 0;
    uint64_t intentsRefused = 0;
    uint64_t statesApplied = 0;
    uint64_t replaySent = 0;
    uint64_t digsAwarded = 0;
    uint64_t duplicateDigsRefused = 0;
    uint64_t oreDrops = 0;
    size_t moundCount = 0;
};

void Install(coop::net::Session* session);
void Tick();
void OnDisconnect();
void OnPeerGone(uint8_t slot);

void OnIntent(int senderSlot, const coop::net::WorldActionIntentPayload& p);
void OnState(const coop::net::WorldActionStatePayload& p);
void QueueConnectBroadcastForSlot(int slot);

bool HostSeedMound(uint32_t moundId, float x, float y, float z, const char* lootClass);
uint32_t ClientSendIntent(uint32_t targetId, coop::bury_policy::BuryOp op,
                          float x, float y, float z, float radiusOrVal,
                          const char* className);

Stats DebugStats();

}  // namespace coop::bury_sync
