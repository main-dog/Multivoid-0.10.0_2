// Every client judges the active walker's mesh bounds against its own camera
// and WasRecentlyRendered(3). Report the first result and changes on the
// ordered WalkerSeen stream. The pursuit target and viewer are independent.

#pragma once

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::walker_gaze {

// Subscribe to the copies' hunt, once, from a client's session start. Game thread.
void Install(coop::net::Session& session);

// Once per gameplay tick, while the session holds active walker copies.
void Tick();

// The session ended: nothing is held and nothing is sent. Game thread.
void OnDisconnect();

}  // namespace coop::walker_gaze
