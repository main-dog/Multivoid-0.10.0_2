// coop/props/prop_verb_sync.h -- host-authoritative B16 prop verb engine.
//
// Uses existing AnyClass script_gate rows (actionOptionIndex, addDamage) to intercept allowlisted
// B16.2/B16.3/B16.6/B16.7/B16.8 prop verbs, route client intents to the host (PropVerbIntent),
// judge reach/class/bounds/dedup/monotonicity via prop_verb_policy.h, broadcast PropVerbState,
// and replay the ledger to late-joining / reconnecting clients.
//
// Classes already owned by prop_act_request.cpp (such as prop_food_mre_C) are skipped by the
// AnyClass watch; prop_act_request.cpp delegates PreMre through InterceptClientAction().

#pragma once

#include "coop/net/protocol.h"
#include "ue_wrap/core/script_gate.h"

#include <cstdint>

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::prop_verb_sync {

struct Stats {
    uint64_t intentsSent = 0;
    uint64_t intentsAccepted = 0;
    uint64_t intentsRefused = 0;
    uint64_t statesApplied = 0;
    uint64_t replaySent = 0;
    size_t ledgerSize = 0;
};

// Both roles, pre-world: binds session and registers AnyClass watches once per process.
void Install(coop::net::Session* session);

// Game thread, once per gameplay tick: settles watches and handles periodic housekeeping.
void Tick();

// Both roles: clears per-session ledger/dedup/stats on disconnect.
void OnDisconnect();

// Host: clears per-slot dedup state when a client disconnects (so REJOIN reqIds are not falsely refused).
void OnPeerGone(uint8_t slot);

// Host: receives PropVerbIntent from a seated client slot.
void OnIntent(int senderSlot, const coop::net::PropVerbIntentPayload& p);

// Client: receives PropVerbState from the host.
void OnState(const coop::net::PropVerbStatePayload& p);

// Host: replays the accepted ledger to a newly world-ready client slot.
void QueueConnectBroadcastForSlot(int slot);

// Called by prop_act_request.cpp::PreMre so MRE action 4 rides PropVerbIntent instead of
// running client-side unpack (RAW-478, RAW-617 #3). Returns Cancel when intercepted.
ue_wrap::script_gate::Verdict InterceptClientAction(const ue_wrap::script_gate::Call& call);

// Publish a host-side verb state (e.g. from b16_drill or local host action) directly into the
// ledger and broadcast it to all world-ready clients.
bool HostCommitState(uint32_t eid, uint8_t actorSlot, coop::net::PropVerbKind verb,
                     int32_t actionIndex, float value, float value2, uint8_t flags,
                     const char* className, const char* text = nullptr);

// Send a client-side verb intent to the host (used by hooks and b16_drill).
uint32_t ClientSendIntent(uint32_t eid, coop::net::PropVerbKind verb,
                          int32_t actionIndex, float value, float value2, uint8_t flags,
                          const char* className, const char* text = nullptr);

Stats DebugStats();

}  // namespace coop::prop_verb_sync
