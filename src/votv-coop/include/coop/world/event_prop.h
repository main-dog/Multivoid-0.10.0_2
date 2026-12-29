#pragma once
#include <cstdint>

namespace coop::net {
class Session;
struct EventPropIntentPayload;
}

namespace coop::event_prop {
void Install(net::Session& session);
void OnIntent(net::Session& session, const net::EventPropIntentPayload& p, uint8_t slot);
void OnDisconnect();
uint32_t ReadSnow(void* actor);
bool ApplySnow(void* actor, uint32_t value);
}
