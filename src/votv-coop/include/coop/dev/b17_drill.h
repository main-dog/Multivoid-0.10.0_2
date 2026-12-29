// coop/dev/b17_drill.h -- live LAN+REJOIN drill for Block B17 (VOTVCOOP_B17_DRILL).
//
// Modes:
//   build_link   -- B17.1 building_sync + B17.2 link_sync + REJOIN ledger replay
//   content_bury -- B17.3 content_sync + RAW-242 laptop guard + B17.4 bury_sync + REJOIN replay
//   shots_rc     -- B17.5 shot_sync + B17.6 rc_control_sync lease release on disconnect & REJOIN

#pragma once

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::dev::b17_drill {

void Tick(coop::net::Session& session);
void OnDisconnect();

}  // namespace coop::dev::b17_drill
