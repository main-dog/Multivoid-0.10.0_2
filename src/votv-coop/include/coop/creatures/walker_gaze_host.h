// A walking mannequin freezes for the host or any nearby living viewer.
// Each client already combines its own frustum and rendered tests.
// The host preserves the Blueprint's own looking flag and release timer,
// answering its two native queries only at the walker's pinned call sites.
// Levels survive retargeting until hunt end, disconnection or a clear.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct WalkerSeenPayload;
}  // namespace coop::net

// WHERE THE LEVEL IS JUDGED. Source and MTA judge a player's view on the server: Source asks the player entity whether a point is
// in its view cone (reference/source-sdk-2013/src/game/server/ai_playerally.cpp:426-433), and MTA carries the camera rotation to
// the server in the player's puresync (reference/mtasa-blue/Server/mods/deathmatch/logic/packets/CPlayerPuresyncPacket.cpp:202-204).
// Here the walker's test is a frustum test plus WasRecentlyRendered, and rendering is per viewer: the host cannot render a
// client's view. Each peer controls one bit for each walker within reach.
namespace coop::walker_gaze_host {

// Maximum viewer distance: the Blueprint's own 20000 uu hunt range and a
// margin.
inline constexpr float kWalkerGazeReachCm = 30000.f;

// The host's subscriptions to the target module, once for the process, from the session's first tick. A client pays nothing.
// Game thread.
void Install(coop::net::Session& session);

// Each viewer controls only its own bit. Setting it requires a live body
// within reach. Leaving the area never prevents clearing an existing bit.
void OnSeen(const coop::net::WalkerSeenPayload& p, uint8_t senderSlot);

// Number of gaze reads processed by the hooks during this session.
uint32_t AnsweredReads();

// A peer left: its level is dropped from every walker. Game thread.
void OnPeerLeft(uint8_t slot);

// The session ended: every level is dropped, the hooks are disarmed and the refusals are said. Game thread.
void OnDisconnect();

}  // namespace coop::walker_gaze_host
