// coop/props/bucket_sync.h -- host-authoritative water and concrete levels for buckets (B16.4).
//
// Covers prop_bucket_C and all subclasses such as prop_bucket_mop_C (RAW-488, RAW-489, RAW-163,
// RAW-613) by resolving water/waterLevel and concrete/cement reflectively and syncing through
// PropVerbState on a 250 ms host poll plus immediate intent/state handling.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::bucket_sync {

struct Stats {
    uint64_t polls = 0;
    uint64_t statesSent = 0;
    uint64_t statesReceived = 0;
    uint64_t statesApplied = 0;
    size_t tracked = 0;
    size_t pending = 0;
};

void Install(coop::net::Session* s);
void Tick(coop::net::Session* s);
void OnDisconnect();

void OnClientVerbState(uint32_t eid, float water, float concrete, uint8_t flags);
void QueueConnectBroadcastForSlot(int slot);

// Direct helper for b16_drill / host tests to commit a bucket water/concrete change.
bool HostReadBucket(void* actor, float& outWater, float& outConcrete);
bool HostWriteBucket(void* actor, float water, float concrete);
bool IsBucketActor(void* actor);
Stats DebugStats();

}  // namespace coop::bucket_sync
