#pragma once
namespace coop::net { class Session; }
namespace coop::dev::b11_drill {
void Tick(net::Session& session);
void TickReference();
bool IsReference();
}
