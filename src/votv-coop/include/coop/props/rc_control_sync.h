// coop/props/rc_control_sync.h -- host-authoritative B17.6 recon drone & sled pilot lease sync.

#pragma once

#include "coop/net/protocol.h"
#include "coop/props/rc_control_policy.h"

#include <cstdint>

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::rc_control_sync {

inline constexpr uint8_t kDomainId = 3;

struct Stats {
    uint64_t intentsSent = 0;
    uint64_t intentsAccepted = 0;
    uint64_t intentsRefused = 0;
    uint64_t statesApplied = 0;
    uint64_t autoReleased = 0;
    uint64_t replaySent = 0;
    size_t activeLeases = 0;
};

void Install(coop::net::Session* session);
void Tick();
void OnDisconnect();
void OnPeerGone(uint8_t slot);

void OnIntent(int senderSlot, const coop::net::WorldActionIntentPayload& p);
void OnState(const coop::net::WorldActionStatePayload& p);
void QueueConnectBroadcastForSlot(int slot);

uint32_t ClientSendOp(uint32_t actorId, coop::rc_control_policy::RcOp op,
                      float x, float y, float z, float energy, uint8_t flags,
                      const char* className);

Stats DebugStats();

}  // namespace coop::rc_control_sync
