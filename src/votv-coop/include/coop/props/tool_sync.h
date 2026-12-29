#pragma once
#include <cstdint>
namespace coop::net { class Session; struct ToolUseIntentPayload; }
namespace coop::tool_sync {
void Tick(net::Session&);
void OnIntent(net::Session&, uint8_t slot, const net::ToolUseIntentPayload&);
void OnDisconnect();
}
