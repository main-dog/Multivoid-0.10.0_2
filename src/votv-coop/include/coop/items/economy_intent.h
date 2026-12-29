// coop/items/economy_intent.h -- host-authoritative economy intents (ATM withdraw/deposit,
// achievement awards paid once per save, vending machine hand-view coin routing).
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct EconomyIntentPayload;
}  // namespace coop::net

namespace coop::economy_intent {

void Install(coop::net::Session* session);
void Tick();
void OnIntent(coop::net::Session& session, const coop::net::EconomyIntentPayload& payload,
              uint8_t senderSlot);
void OnWorldChange();
void OnDisconnect();

// Test/drill helpers:
// Mark an achievement as paid (or query whether it has already been paid for the active save).
bool IsAwardPaid(const char* achievementName);
void ResetPaidAwardsForTest();

}  // namespace coop::economy_intent
