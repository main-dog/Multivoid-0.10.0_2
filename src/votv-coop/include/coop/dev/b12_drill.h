#pragma once
namespace coop::net { class Session; }
namespace coop::dev::b12_drill {
void Tick(net::Session& session);
void OnDisconnect();
}
