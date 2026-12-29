// coop/world/shot_sync.h -- host-authoritative B17.5 weapon shots, beams & thrown sticks sync.

#pragma once

#include "coop/net/protocol.h"
#include "coop/world/shot_policy.h"

#include <cstdint>

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::shot_sync {

inline constexpr uint8_t kDomainId = 2;

struct Stats {
    uint64_t intentsSent = 0;
    uint64_t intentsAccepted = 0;
    uint64_t intentsRefused = 0;
    uint64_t statesApplied = 0;
    uint64_t muzzleOffsetsApplied = 0;
};

void Install(coop::net::Session* session);
void Tick();
void OnDisconnect();
void OnPeerGone(uint8_t slot);

void OnIntent(int senderSlot, const coop::net::WorldActionIntentPayload& p);
void OnState(const coop::net::WorldActionStatePayload& p);

uint32_t ClientSendShot(uint32_t shotId, coop::shot_policy::ShotOp op,
                        float ox, float oy, float oz,
                        float dx, float dy, float dz,
                        const char* className);

Stats DebugStats();

}  // namespace coop::shot_sync
