// coop/world/content_sync.h -- host-authoritative B17.3 object content & policy sync.

#pragma once

#include "coop/net/protocol.h"
#include "coop/world/content_policy.h"

#include <cstdint>

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::content_sync {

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

void SetPolicyMode(coop::content_policy::ContentPolicyMode mode);
coop::content_policy::ContentPolicyMode GetPolicyMode();

void OnIntent(int senderSlot, const coop::net::ContentSyncIntentPayload& p);
void OnState(const coop::net::ContentSyncStatePayload& p);
void QueueConnectBroadcastForSlot(int slot);

bool HostCommitContent(uint32_t targetEid, uint8_t actorSlot, coop::content_policy::ContentKind kind,
                       uint64_t contentHash, uint8_t flags, const char* path);

uint32_t ClientSendIntent(uint32_t targetEid, coop::content_policy::ContentKind kind,
                          uint64_t contentHash, uint8_t flags, const char* path);

Stats DebugStats();

}  // namespace coop::content_sync
