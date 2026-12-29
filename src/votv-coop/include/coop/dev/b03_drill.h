// coop/dev/b03_drill.h -- [dev] isolated live verification drill for B03.1-B03.5.
// Modes via VOTVCOOP_B03_DRILL:
//   1 = local background threads, unreadable/missing dir scan, malformed file, hook stability (-Solo)
//   2 = colliding particle game-thread patch (RAW-272 / Q-09), tentacleBall_C isolation + clean exit (PAIR)
//   3 = cold kismet_timer::Clear + live script_gate loop warn (256) / break (512) + normal call (-Solo)
//   4 = object_index ABA, grime decal delete, destroying held prop, mirror >16 primitives (PAIR)
//   5 = skin_preview mannequin, sounds/fonts, 40 overlay texture cycles, ATV across world change (PAIR)
// Inert unless VOTVCOOP_B03_DRILL is 1 through 5.

#pragma once

namespace coop::net { class Session; }

namespace coop::dev::b03_drill {

void Tick(coop::net::Session& session);
void RenderTick();
void OnDisconnect();

}  // namespace coop::dev::b03_drill
