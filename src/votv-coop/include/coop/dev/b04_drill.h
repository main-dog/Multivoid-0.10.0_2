// coop/dev/b04_drill.h -- isolated live verification drill for Block B04 (local/LAN security,
// identity, TV links, F1 cheats, permissions/moderation, and host request validation).
// Env: VOTVCOOP_B04_DRILL=1..6 (0/unset = off).

#pragma once

namespace coop::net { class Session; }

namespace coop::dev::b04_drill {

void Tick(coop::net::Session& session);
void OnDisconnect();

}  // namespace coop::dev::b04_drill
