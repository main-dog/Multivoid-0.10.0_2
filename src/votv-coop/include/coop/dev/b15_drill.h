#pragma once
namespace coop::net { class Session; }
namespace coop::dev::b15_drill {
void Tick(net::Session& session);
void TickSolo();
void OnDisconnect();
}
