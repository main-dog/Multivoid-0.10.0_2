#pragma once

namespace coop::net { class Session; }
namespace coop::dev::b10_drill {
void Tick(net::Session& session);
void OnDisconnect();
}
