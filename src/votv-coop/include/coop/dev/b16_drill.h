// coop/dev/b16_drill.h -- live rig drill for Block B16 (VOTVCOOP_B16_DRILL).
//
// Modes:
//   actions -- B16.1/B16.2/B16.3/B16.6/B16.7/B16.8 prop_verb_sync intent/state/refusal/replay
//   fluids  -- B16.4 fireext_thrust_sync + bucket_sync charge/spray/water/concrete/monotonicity
//   world   -- B16.5/B16.6 window_stroke reach, grime/spill policies, waspSwarm allowlist, plant

#pragma once

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::dev::b16_drill {

void Tick(coop::net::Session& session);
void OnDisconnect();

}  // namespace coop::dev::b16_drill
